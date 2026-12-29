#include "common/bw_dx7_bridge_abi.h"
#include "common/bw_logger.h"
#include "dx7/dx7_abi.h"
#include "dx7/dx7_assets.h"
#include "dx7/dx7_blast_mask.h"
#include "dx7/dx7_bridge.h"
#ifdef BW_ENABLE_CAPTURE_AB
#include "dx7/dx7_capture.h"
#endif
#include "dx7/dx7_config.h"
#include "dx7/dx7_d3d.h"
#include "dx7/dx7_d3d11.h"
#include "dx7/dx7_ddraw.h"
#include "dx7/dx7_device.h"
#include "dx7/dx7_formats.h"
#include "dx7/dx7_glb.h"
#include "dx7/dx7_grass.h"
#include "dx7/dx7_guids.h"
#include "dx7/dx7_mesh_override.h"
#include "dx7/dx7_pbr.h"
#include "dx7/dx7_shaders.h"
#include "dx7/dx7_state.h"
#include "dx7/dx7_surface.h"
#include "dx7/dx7_vb.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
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

// Slice 2 follow-up f3: StateBlockRecord holds COM-AddRef'd textures and must be move-only.
static_assert(!std::is_copy_constructible_v<bw::dx7::StateBlockRecord>, "StateBlockRecord must not be copy-constructible");
static_assert(!std::is_copy_assignable_v<bw::dx7::StateBlockRecord>, "StateBlockRecord must not be copy-assignable");
static_assert(std::is_nothrow_move_constructible_v<bw::dx7::StateBlockRecord>, "StateBlockRecord must be nothrow move-constructible");
static_assert(std::is_nothrow_move_assignable_v<bw::dx7::StateBlockRecord>, "StateBlockRecord must be nothrow move-assignable");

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
    EXPECT(def.shadows.resolution == 4096u);
    EXPECT(std::fabs(def.shadows.cascade0Distance - 18.0f) < 0.001f);
    EXPECT(std::fabs(def.shadows.cascade1Distance - 55.0f) < 0.001f);
    EXPECT(std::fabs(def.shadows.cascade2Distance - 135.0f) < 0.001f);
    EXPECT(std::fabs(def.shadows.softness - 0.65f) < 0.001f);
    EXPECT(std::fabs(def.shadows.strength - 0.85f) < 0.001f);
    EXPECT(def.shadows.skipStockShadowRtt == false);
    EXPECT(def.terrain.microDetail == true);
    EXPECT(std::fabs(def.terrain.microDetailStrength - 0.22f) < 0.001f);
    EXPECT(std::fabs(def.terrain.microNormalStrength - 0.18f) < 0.001f);
    EXPECT(std::fabs(def.terrain.microDetailScale - 1.6f) < 0.001f);
    EXPECT(std::fabs(def.terrain.microDetailFadeStart - 35.0f) < 0.001f);
    EXPECT(std::fabs(def.terrain.microDetailFadeEnd - 95.0f) < 0.001f);
    EXPECT(def.terrain.grassQuality == 3u);
    EXPECT(std::fabs(def.terrain.grassHeight - 0.40f) < 0.001f);
    EXPECT(std::fabs(def.terrain.grassDensity - 1.0f) < 0.001f);
    EXPECT(std::fabs(def.terrain.grassDistance - 75.0f) < 0.001f);
    EXPECT(std::fabs(def.terrain.grassWind - 1.0f) < 0.001f);
    EXPECT(std::fabs(def.terrain.grassCrackTufts - 0.35f) < 0.001f);
    EXPECT(def.terrain.grassInteractive == true);
    EXPECT(def.terrain.grassBlastCutout == true);
    EXPECT(std::fabs(def.terrain.terrainScorchStrength - 0.45f) < 0.001f);
    EXPECT(def.graphics.maxFps == 0);
    EXPECT(def.graphics.fxaa == true);
    EXPECT(def.graphics.ssao == true);
    EXPECT(std::fabs(def.graphics.ssaoStrength - 0.55f) < 0.001f);
    EXPECT(def.graphics.dynamicLights == true);
    EXPECT(std::fabs(def.graphics.dynamicLightIntensity - 1.0f) < 0.001f);
    EXPECT(def.graphics.adaptiveFog == true);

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
        "Cascade0Distance = 22.5\n"
        "Cascade1Distance = 75.25\n"
        "Cascade2Distance = 260.5\n"
        "Softness = 1.5\n"
        "Strength = 0.8\n"
        "SkipStockShadowRtt = 1\n"
        "[Terrain]\n"
        "MicroDetail = false\n"
        "MicroDetailStrength = 0.35\n"
        "MicroNormalStrength = 0.25\n"
        "MicroDetailScale = 2.4\n"
        "MicroDetailFadeStart = 45.0\n"
        "MicroDetailFadeEnd = 120.0\n"
        "GrassQuality = 2\n"
        "GrassHeight = 0.65\n"
        "GrassDensity = 1.50\n"
        "GrassDistance = 110.0\n"
        "GrassWind = 1.80\n"
        "GrassCrackTufts = 0.75\n"
        "GrassInteractive = 0\n"
        "GrassBlastCutout = 0\n"
        "TerrainScorchStrength = 0.72\n"
        "[Graphics]\n"
        "MaxFps = 144\n"
        "Fxaa = 0\n"
        "Ssao = false\n"
        "SsaoStrength = 1.15\n"
        "DynamicLights = off\n"
        "DynamicLightIntensity = 1.85\n"
        "AdaptiveFog = 0\n";

    const bw::dx7::Dx7Config custom = bw::dx7::ParseDx7ConfigText(iniText);
    EXPECT(custom.renderer.anisotropy == 8u);
    EXPECT(custom.renderer.vsync == false);
    EXPECT(custom.renderer.debugLayer == true);
    EXPECT(custom.shadows.enabled == false);
    EXPECT(custom.shadows.resolution == 4096u);
    EXPECT(std::fabs(custom.shadows.cascade0Distance - 22.5f) < 0.001f);
    EXPECT(std::fabs(custom.shadows.cascade1Distance - 75.25f) < 0.001f);
    EXPECT(std::fabs(custom.shadows.cascade2Distance - 260.5f) < 0.001f);
    EXPECT(std::fabs(custom.shadows.softness - 1.5f) < 0.001f);
    EXPECT(std::fabs(custom.shadows.strength - 0.8f) < 0.001f);
    EXPECT(custom.shadows.skipStockShadowRtt == true);
    EXPECT(custom.terrain.microDetail == false);
    EXPECT(std::fabs(custom.terrain.microDetailStrength - 0.35f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.microNormalStrength - 0.25f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.microDetailScale - 2.4f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.microDetailFadeStart - 45.0f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.microDetailFadeEnd - 120.0f) < 0.001f);
    EXPECT(custom.terrain.grassQuality == 2u);
    EXPECT(std::fabs(custom.terrain.grassHeight - 0.65f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.grassDensity - 1.50f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.grassDistance - 110.0f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.grassWind - 1.80f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.grassCrackTufts - 0.75f) < 0.001f);
    EXPECT(custom.terrain.grassInteractive == false);
    EXPECT(custom.terrain.grassBlastCutout == false);
    EXPECT(std::fabs(custom.terrain.terrainScorchStrength - 0.72f) < 0.001f);
    EXPECT(custom.graphics.maxFps == 144);
    EXPECT(custom.graphics.fxaa == false);
    EXPECT(custom.graphics.ssao == false);
    EXPECT(std::fabs(custom.graphics.ssaoStrength - 1.15f) < 0.001f);
    EXPECT(custom.graphics.dynamicLights == false);
    EXPECT(std::fabs(custom.graphics.dynamicLightIntensity - 1.85f) < 0.001f);
    EXPECT(custom.graphics.adaptiveFog == false);

    // Out-of-range clamping, snapping, and invalid token resilience.
    const std::string badText =
        "[Renderer]\n"
        "Anisotropy=12\n"
        "VSync=maybe\n"
        "[Shadows]\n"
        "Resolution=512\n"
        "Cascade0Distance=80.0\n"
        "Cascade1Distance=30.0\n"
        "Cascade2Distance=20.0\n"
        "Softness=nan\n"
        "Strength=9.9\n"
        "[Terrain]\n"
        "MicroDetailStrength=-5.0\n"
        "MicroDetailScale=inf\n"
        "MicroDetailFadeStart=100.0\n"
        "MicroDetailFadeEnd=50.0\n"
        "GrassQuality=99\n"
        "GrassHeight=0.01\n"
        "GrassDensity=9.5\n"
        "GrassDistance=5.0\n"
        "GrassWind=10.0\n"
        "GrassCrackTufts=-0.5\n"
        "GrassInteractive=maybe\n"
        "GrassBlastCutout=maybe\n"
        "TerrainScorchStrength=-0.5\n"
        "[Graphics]\n"
        "MaxFps=999\n"
        "SsaoStrength=9.0\n"
        "DynamicLightIntensity=-5.0\n"
        "AdaptiveFog=maybe\n";

    const bw::dx7::Dx7Config clamped = bw::dx7::ParseDx7ConfigText(badText);
    EXPECT(clamped.renderer.anisotropy == 16u);
    EXPECT(clamped.renderer.vsync == true);
    EXPECT(clamped.shadows.resolution == 1024u);
    EXPECT(std::fabs(clamped.shadows.cascade0Distance - 80.0f) < 0.001f);
    EXPECT(clamped.shadows.cascade1Distance >= clamped.shadows.cascade0Distance + 10.0f);
    EXPECT(clamped.shadows.cascade2Distance >= clamped.shadows.cascade1Distance + 10.0f);
    EXPECT(std::fabs(clamped.shadows.softness - 0.65f) < 0.001f);
    EXPECT(std::fabs(clamped.shadows.strength - 1.0f) < 0.001f);
    EXPECT(std::fabs(clamped.terrain.microDetailStrength - 0.0f) < 0.001f);
    EXPECT(std::fabs(clamped.terrain.microDetailScale - 1.6f) < 0.001f);
    EXPECT(clamped.terrain.microDetailFadeEnd >= clamped.terrain.microDetailFadeStart + 1.0f);
    EXPECT(clamped.terrain.grassQuality == 3u);
    EXPECT(std::fabs(clamped.terrain.grassHeight - 0.10f) < 0.001f);
    EXPECT(std::fabs(clamped.terrain.grassDensity - 2.00f) < 0.001f);
    EXPECT(std::fabs(clamped.terrain.grassDistance - 20.0f) < 0.001f);
    EXPECT(std::fabs(clamped.terrain.grassWind - 3.0f) < 0.001f);
    EXPECT(std::fabs(clamped.terrain.grassCrackTufts - 0.0f) < 0.001f);
    EXPECT(clamped.terrain.grassInteractive == true);
    EXPECT(clamped.terrain.grassBlastCutout == true);
    EXPECT(std::fabs(clamped.terrain.terrainScorchStrength - 0.0f) < 0.001f);
    EXPECT(clamped.graphics.maxFps == 500);
    EXPECT(std::fabs(clamped.graphics.ssaoStrength - 1.5f) < 0.001f);
    EXPECT(std::fabs(clamped.graphics.dynamicLightIntensity - 0.0f) < 0.001f);
    EXPECT(clamped.graphics.adaptiveFog == true);

    const bw::dx7::Dx7Config negFps = bw::dx7::ParseDx7ConfigText(
        "[Terrain]\nGrassQuality=-2\nGrassHeight=5.0\nGrassDensity=0.05\nGrassDistance=500.0\n"
        "GrassWind=-1.0\nGrassCrackTufts=4.0\nTerrainScorchStrength=2.5\n"
        "[Graphics]\nMaxFps=-10\nSsaoStrength=nan\nDynamicLightIntensity=inf\n");
    EXPECT(negFps.terrain.grassQuality == 0u);
    EXPECT(std::fabs(negFps.terrain.grassHeight - 1.50f) < 0.001f);
    EXPECT(std::fabs(negFps.terrain.grassDensity - 0.25f) < 0.001f);
    EXPECT(std::fabs(negFps.terrain.grassDistance - 180.0f) < 0.001f);
    EXPECT(std::fabs(negFps.terrain.grassWind - 0.0f) < 0.001f);
    EXPECT(std::fabs(negFps.terrain.grassCrackTufts - 1.50f) < 0.001f);
    EXPECT(std::fabs(negFps.terrain.terrainScorchStrength - 1.0f) < 0.001f);
    EXPECT(negFps.graphics.maxFps == 0);
    EXPECT(std::fabs(negFps.graphics.ssaoStrength - 0.55f) < 0.001f);
    EXPECT(std::fabs(negFps.graphics.dynamicLightIntensity - 1.0f) < 0.001f);

    const bw::dx7::Dx7Config badGrassTokens = bw::dx7::ParseDx7ConfigText(
        "[Terrain]\nGrassQuality=maybe\nGrassHeight=nan\nGrassDensity=inf\n"
        "GrassDistance=-inf\nGrassWind=nan\nGrassCrackTufts=abc\nTerrainScorchStrength=nan\n");
    EXPECT(badGrassTokens.terrain.grassQuality == 3u);
    EXPECT(std::fabs(badGrassTokens.terrain.grassHeight - 0.40f) < 0.001f);
    EXPECT(std::fabs(badGrassTokens.terrain.grassDensity - 1.0f) < 0.001f);
    EXPECT(std::fabs(badGrassTokens.terrain.grassDistance - 75.0f) < 0.001f);
    EXPECT(std::fabs(badGrassTokens.terrain.grassWind - 1.0f) < 0.001f);
    EXPECT(std::fabs(badGrassTokens.terrain.grassCrackTufts - 0.35f) < 0.001f);
    EXPECT(std::fabs(badGrassTokens.terrain.terrainScorchStrength - 0.45f) < 0.001f);

    const bw::dx7::Dx7Config infScorch = bw::dx7::ParseDx7ConfigText(
        "[Terrain]\nTerrainScorchStrength=inf\n");
    EXPECT(std::fabs(infScorch.terrain.terrainScorchStrength - 0.45f) < 0.001f);

    // Legacy 2-cascade INI upgrade: Cascade1Distance > default Cascade2Distance without Cascade2Distance
    // must automatically push Cascade2Distance strictly above Cascade1Distance (c0 < c1 < c2).
    {
        const bw::dx7::Dx7Config legacy = bw::dx7::ParseDx7ConfigText(
            "[Shadows]\nCascade0Distance=40.0\nCascade1Distance=140.0\n");
        EXPECT(std::fabs(legacy.shadows.cascade0Distance - 40.0f) < 0.001f);
        EXPECT(std::fabs(legacy.shadows.cascade1Distance - 140.0f) < 0.001f);
        EXPECT(legacy.shadows.cascade2Distance >= legacy.shadows.cascade1Distance + 10.0f);

        const bw::dx7::Dx7Config legacyMax = bw::dx7::ParseDx7ConfigText(
            "[Shadows]\nCascade0Distance=500.0\nCascade1Distance=1000.0\n");
        EXPECT(std::fabs(legacyMax.shadows.cascade0Distance - 500.0f) < 0.001f);
        EXPECT(std::fabs(legacyMax.shadows.cascade1Distance - 1000.0f) < 0.001f);
        EXPECT(legacyMax.shadows.cascade2Distance > legacyMax.shadows.cascade1Distance);
        EXPECT(legacyMax.shadows.cascade2Distance >= 1010.0f);
    }

    // Missing INI must return defaults without creating a partial file.
    const auto tempDir = MakeUniqueTempDir(L"config");
    const auto missingIni = tempDir / L"soa_bw.ini";
    const bw::dx7::Dx7Config missingCfg = bw::dx7::LoadDx7Config(missingIni.wstring());
    EXPECT(missingCfg.renderer.anisotropy == 16u);
    EXPECT(missingCfg.shadows.resolution == 4096u);
    EXPECT(std::fabs(missingCfg.shadows.strength - 0.85f) < 0.001f);
    EXPECT(!std::filesystem::exists(missingIni));

    // Verify invalid strength falls back to default 0.85f and 2048 resolution parses cleanly.
    const bw::dx7::Dx7Config fallbackCheck = bw::dx7::ParseDx7ConfigText(
        "[Shadows]\nResolution=2048\nStrength=nan\n");
    EXPECT(fallbackCheck.shadows.resolution == 2048u);
    EXPECT(std::fabs(fallbackCheck.shadows.strength - 0.85f) < 0.001f);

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
    EXPECT(logContent.find("C2=260.5") != std::string::npos);
    EXPECT(logContent.find("GrassQ=2, GrassH=0.65") != std::string::npos);
    EXPECT(logContent.find("Graphics(MaxFps=144") != std::string::npos);
    EXPECT(!ContainsEmDash(logContent));
    EXPECT(!ContainsEmDash(bw::dx7::FormatDx7ConfigSummary(diskCfg)));

    // Live grass hot-reload: ReloadDx7GrassConfigFromFile updates ONLY the 7 grass fields,
    // leaving non-grass settings untouched, and returns false on missing file.
    {
        bw::dx7::Dx7Config liveCfg = diskCfg;
        EXPECT(!bw::dx7::ReloadDx7GrassConfigFromFile((tempDir / L"does_not_exist.ini").wstring(), liveCfg));
        EXPECT(liveCfg.terrain.grassQuality == 2u);
        EXPECT(std::fabs(liveCfg.terrain.grassHeight - 0.65f) < 0.001f);

        const auto reloadIni = tempDir / L"hot_reload.ini";
        {
            std::ofstream ofs(reloadIni, std::ios::binary);
            ofs << "[Renderer]\nAnisotropy=1\nVSync=1\n"
                << "[Shadows]\nEnabled=1\nResolution=1024\n"
                << "[Terrain]\nMicroDetail=1\nMicroDetailStrength=0.99\n"
                << "GrassQuality=1\nGrassHeight=0.85\nGrassDensity=1.75\n"
                << "GrassDistance=140.0\nGrassWind=2.25\nGrassCrackTufts=0.15\nGrassInteractive=1\n"
                << "GrassBlastCutout=1\nTerrainScorchStrength=0.25\n"
                << "[Graphics]\nMaxFps=30\nFxaa=1\n";
        }

        EXPECT(bw::dx7::ReloadDx7GrassConfigFromFile(reloadIni.wstring(), liveCfg));
        // Non-grass fields must remain untouched!
        EXPECT(liveCfg.renderer.anisotropy == 8u);
        EXPECT(liveCfg.renderer.vsync == false);
        EXPECT(liveCfg.shadows.enabled == false);
        EXPECT(liveCfg.shadows.resolution == 4096u);
        EXPECT(liveCfg.terrain.microDetail == false);
        EXPECT(std::fabs(liveCfg.terrain.microDetailStrength - 0.35f) < 0.001f);
        EXPECT(liveCfg.graphics.maxFps == 144);
        EXPECT(liveCfg.graphics.fxaa == false);
        // All 7 grass fields + 2 Stage 5.6 blast/scorch fields must be updated!
        EXPECT(liveCfg.terrain.grassQuality == 1u);
        EXPECT(std::fabs(liveCfg.terrain.grassHeight - 0.85f) < 0.001f);
        EXPECT(std::fabs(liveCfg.terrain.grassDensity - 1.75f) < 0.001f);
        EXPECT(std::fabs(liveCfg.terrain.grassDistance - 140.0f) < 0.001f);
        EXPECT(std::fabs(liveCfg.terrain.grassWind - 2.25f) < 0.001f);
        EXPECT(std::fabs(liveCfg.terrain.grassCrackTufts - 0.15f) < 0.001f);
        EXPECT(liveCfg.terrain.grassInteractive == true);
        EXPECT(liveCfg.terrain.grassBlastCutout == true);
        EXPECT(std::fabs(liveCfg.terrain.terrainScorchStrength - 0.25f) < 0.001f);

        // Throttled (~500 ms) LastWriteTime live hot-reload check.
        uint64_t lastCheckMs = 0u;
        bool hasLastWriteTime = false;
        FILETIME lastWriteTime{};
        bw::dx7::Dx7Config throttledCfg = diskCfg;

        // First check at t=1000 loads reloadIni (GrassHeight=0.85, GrassBlastCutout=1, Scorch=0.25).
        EXPECT(bw::dx7::MaybeReloadDx7GrassConfigAt(
            reloadIni.wstring(), 1000u, lastCheckMs, hasLastWriteTime, lastWriteTime, throttledCfg));
        EXPECT(hasLastWriteTime);
        EXPECT(std::fabs(throttledCfg.terrain.grassHeight - 0.85f) < 0.001f);
        EXPECT(throttledCfg.terrain.grassBlastCutout == true);
        EXPECT(std::fabs(throttledCfg.terrain.terrainScorchStrength - 0.25f) < 0.001f);
        EXPECT(throttledCfg.renderer.anisotropy == 8u);

        // Rewrite file and advance FILETIME deterministically by +2 seconds.
        {
            std::ofstream ofs(reloadIni, std::ios::binary | std::ios::trunc);
            ofs << "[Renderer]\nAnisotropy=2\n"
                << "[Terrain]\nMicroDetail=1\nGrassQuality=3\nGrassHeight=1.20\nGrassInteractive=0\n"
                << "GrassBlastCutout=0\nTerrainScorchStrength=0.90\n";
        }
        ULARGE_INTEGER ftVal{};
        ftVal.LowPart = lastWriteTime.dwLowDateTime;
        ftVal.HighPart = lastWriteTime.dwHighDateTime;
        ftVal.QuadPart += 20'000'000ULL; // +2.0 seconds in 100ns ticks
        FILETIME newerFt{};
        newerFt.dwLowDateTime = ftVal.LowPart;
        newerFt.dwHighDateTime = ftVal.HighPart;
        HANDLE hFile = CreateFileW(reloadIni.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        EXPECT(hFile != INVALID_HANDLE_VALUE);
        if (hFile != INVALID_HANDLE_VALUE) {
            EXPECT(SetFileTime(hFile, nullptr, nullptr, &newerFt) != FALSE);
            CloseHandle(hFile);
        }

        // Within 500 ms window (t=1200): throttled, must not reload yet!
        EXPECT(!bw::dx7::MaybeReloadDx7GrassConfigAt(
            reloadIni.wstring(), 1200u, lastCheckMs, hasLastWriteTime, lastWriteTime, throttledCfg));
        EXPECT(std::fabs(throttledCfg.terrain.grassHeight - 0.85f) < 0.001f);
        EXPECT(throttledCfg.terrain.grassBlastCutout == true);
        EXPECT(std::fabs(throttledCfg.terrain.terrainScorchStrength - 0.25f) < 0.001f);

        // At t=1500 (>= 500 ms elapsed): detects newer LastWriteTime and reloads grass + blast/scorch fields!
        EXPECT(bw::dx7::MaybeReloadDx7GrassConfigAt(
            reloadIni.wstring(), 1500u, lastCheckMs, hasLastWriteTime, lastWriteTime, throttledCfg));
        EXPECT(throttledCfg.terrain.grassQuality == 3u);
        EXPECT(std::fabs(throttledCfg.terrain.grassHeight - 1.20f) < 0.001f);
        EXPECT(throttledCfg.terrain.grassInteractive == false);
        EXPECT(throttledCfg.terrain.grassBlastCutout == false);
        EXPECT(std::fabs(throttledCfg.terrain.terrainScorchStrength - 0.90f) < 0.001f);
        EXPECT(throttledCfg.terrain.microDetail == false);
        EXPECT(throttledCfg.renderer.anisotropy == 8u);

        // At t=2100 with unchanged LastWriteTime: skips reload cleanly!
        EXPECT(!bw::dx7::MaybeReloadDx7GrassConfigAt(
            reloadIni.wstring(), 2100u, lastCheckMs, hasLastWriteTime, lastWriteTime, throttledCfg));
    }

    // SetTerrainConfigOverride on D3D11Backend overrides grass fields independently of runtime config.
    {
        bw::dx7::D3D11Backend backend{};
        bw::dx7::TerrainConfig ov{};
        ov.grassQuality = 1u;
        ov.grassHeight = 1.15f;
        ov.grassInteractive = false;
        backend.SetTerrainConfigOverride(true, ov);
        const bw::dx7::TerrainConfig eff = backend.GetEffectiveTerrainConfig();
        EXPECT(eff.grassQuality == 1u);
        EXPECT(std::fabs(eff.grassHeight - 1.15f) < 0.001f);
        EXPECT(eff.grassInteractive == false);

        backend.SetTerrainConfigOverride(false, bw::dx7::TerrainConfig{});
        const bw::dx7::TerrainConfig restored = backend.GetEffectiveTerrainConfig();
        EXPECT(restored.grassQuality == 3u);
        EXPECT(std::fabs(restored.grassHeight - 0.40f) < 0.001f);
        EXPECT(restored.grassInteractive == true);
    }
#ifndef BW_ENABLE_CAPTURE_AB
    // When capture is compiled out, a [Capture] section in INI must be ignored cleanly.
    const bw::dx7::Dx7Config ignoredCapCfg = bw::dx7::ParseDx7ConfigText(
        "[Capture]\nEnabled=1\nFfmpegPath=ffmpeg.exe\n[Renderer]\nAnisotropy=4\n");
    EXPECT(ignoredCapCfg.renderer.anisotropy == 4u);
    EXPECT(bw::dx7::FormatDx7ConfigSummary(ignoredCapCfg).find("Capture(") == std::string::npos);
#endif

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
    bool foundGetAbiVersion = false;
    bool foundSetSceneMode = false;
    bool foundSetPassTag = false;
    bool foundIsCsmActive = false;
    bool foundShouldSkipShadowRtt = false;
    bool foundMarkWorldGeoEnd = false;
    bool foundMarkWorldEnd = false;
    bool foundSubmitLight = false;
    bool foundSubmitLootMarkers = false;
    bool foundSetSimTime = false;
    bool foundSubmitGrassBenders = false;
    bool foundSetMapBounds = false;
    bool foundSubmitBlastStamps = false;
    bool foundClearBlastMask = false;
    bool foundSaveBlastMask = false;
    bool foundLoadBlastMask = false;
    if (expDir.VirtualAddress != 0) {
        const auto* exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + expDir.VirtualAddress);
        const auto* nameRvas = reinterpret_cast<const DWORD*>(base + exports->AddressOfNames);
        for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
            const char* name = reinterpret_cast<const char*>(base + nameRvas[i]);
            if (std::strcmp(name, "DirectDrawCreate") == 0) foundCreate = true;
            if (std::strcmp(name, "DirectDrawCreateEx") == 0) foundCreateEx = true;
            if (std::strcmp(name, "DirectDrawEnumerateExA") == 0) foundEnumExA = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportGetAbiVersion) == 0) foundGetAbiVersion = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportSetSceneMode) == 0) foundSetSceneMode = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportSetPassTag) == 0) foundSetPassTag = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportIsCsmActive) == 0) foundIsCsmActive = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportShouldSkipStockShadowRtt) == 0) foundShouldSkipShadowRtt = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportMarkWorldGeometryEnd) == 0) foundMarkWorldGeoEnd = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportMarkWorldEnd) == 0) foundMarkWorldEnd = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportSubmitLight) == 0) foundSubmitLight = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportSubmitLootMarkers) == 0) foundSubmitLootMarkers = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportSetSimTime) == 0) foundSetSimTime = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportSubmitGrassBenders) == 0) foundSubmitGrassBenders = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportSetMapBounds) == 0) foundSetMapBounds = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportSubmitBlastStamps) == 0) foundSubmitBlastStamps = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportClearBlastMask) == 0) foundClearBlastMask = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportSaveBlastMask) == 0) foundSaveBlastMask = true;
            if (std::strcmp(name, bw::dx7_bridge::kExportLoadBlastMask) == 0) foundLoadBlastMask = true;
        }
    }
    EXPECT(foundCreate);
    EXPECT(foundCreateEx);
    EXPECT(foundEnumExA);
    EXPECT(foundGetAbiVersion);
    EXPECT(foundSetSceneMode);
    EXPECT(foundSetPassTag);
    EXPECT(foundIsCsmActive);
    EXPECT(foundShouldSkipShadowRtt);
    EXPECT(foundMarkWorldGeoEnd);
    EXPECT(foundMarkWorldEnd);
    EXPECT(foundSubmitLight);
    EXPECT(foundSubmitLootMarkers);
    EXPECT(foundSetSimTime);
    EXPECT(foundSubmitGrassBenders);
    EXPECT(foundSetMapBounds);
    EXPECT(foundSubmitBlastStamps);
    EXPECT(foundClearBlastMask);
    EXPECT(foundSaveBlastMask);
    EXPECT(foundLoadBlastMask);

    using DirectDrawCreateFn = HRESULT(WINAPI*)(GUID*, bw::dx7::IDirectDraw**, IUnknown*);
    using DirectDrawCreateExFn = HRESULT(WINAPI*)(GUID*, LPVOID*, REFIID, IUnknown*);
    using DirectDrawEnumExAFn = HRESULT(WINAPI*)(bw::dx7::LPDDENUMCALLBACKEXA, LPVOID, DWORD);

    const auto pCreate = reinterpret_cast<DirectDrawCreateFn>(GetProcAddress(mod, "DirectDrawCreate"));
    const auto pCreateEx = reinterpret_cast<DirectDrawCreateExFn>(GetProcAddress(mod, "DirectDrawCreateEx"));
    const auto pEnumExA = reinterpret_cast<DirectDrawEnumExAFn>(GetProcAddress(mod, "DirectDrawEnumerateExA"));
    const auto pGetAbiVersion = reinterpret_cast<bw::dx7_bridge::GetAbiVersionFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportGetAbiVersion));
    const auto pSetSceneMode = reinterpret_cast<bw::dx7_bridge::SetSceneModeFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportSetSceneMode));
    const auto pSetPassTag = reinterpret_cast<bw::dx7_bridge::SetPassTagFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportSetPassTag));
    const auto pIsCsmActive = reinterpret_cast<bw::dx7_bridge::IsCsmActiveFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportIsCsmActive));
    const auto pShouldSkipShadowRtt = reinterpret_cast<bw::dx7_bridge::ShouldSkipStockShadowRttFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportShouldSkipStockShadowRtt));
    const auto pMarkWorldGeoEnd = reinterpret_cast<bw::dx7_bridge::MarkWorldGeometryEndFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportMarkWorldGeometryEnd));
    const auto pMarkWorldEnd = reinterpret_cast<bw::dx7_bridge::MarkWorldEndFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportMarkWorldEnd));
    const auto pSubmitLight = reinterpret_cast<bw::dx7_bridge::SubmitLightFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportSubmitLight));
    const auto pSubmitLootMarkers = reinterpret_cast<bw::dx7_bridge::SubmitLootMarkersFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportSubmitLootMarkers));
    const auto pSetSimTime = reinterpret_cast<bw::dx7_bridge::SetSimTimeFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportSetSimTime));
    const auto pSubmitGrassBenders = reinterpret_cast<bw::dx7_bridge::SubmitGrassBendersFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportSubmitGrassBenders));
    const auto pSetMapBounds = reinterpret_cast<bw::dx7_bridge::SetMapBoundsFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportSetMapBounds));
    const auto pSubmitBlastStamps = reinterpret_cast<bw::dx7_bridge::SubmitBlastStampsFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportSubmitBlastStamps));
    const auto pClearBlastMask = reinterpret_cast<bw::dx7_bridge::ClearBlastMaskFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportClearBlastMask));
    const auto pSaveBlastMask = reinterpret_cast<bw::dx7_bridge::SaveBlastMaskFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportSaveBlastMask));
    const auto pLoadBlastMask = reinterpret_cast<bw::dx7_bridge::LoadBlastMaskFn>(
        GetProcAddress(mod, bw::dx7_bridge::kExportLoadBlastMask));
    EXPECT(pCreate != nullptr);
    EXPECT(pCreateEx != nullptr);
    EXPECT(pEnumExA != nullptr);
    EXPECT(pGetAbiVersion != nullptr);
    if (pGetAbiVersion) {
        EXPECT(pGetAbiVersion() == bw::dx7_bridge::kBwDx7BridgeAbiVersion);
    }
    EXPECT(pSetSceneMode != nullptr);
    EXPECT(pSetPassTag != nullptr);
    EXPECT(pIsCsmActive != nullptr);
    EXPECT(pShouldSkipShadowRtt != nullptr);
    EXPECT(pMarkWorldGeoEnd != nullptr);
    EXPECT(pMarkWorldEnd != nullptr);
    EXPECT(pSubmitLight != nullptr);
    EXPECT(pSubmitLootMarkers != nullptr);
    EXPECT(pSetSimTime != nullptr);
    EXPECT(pSubmitGrassBenders != nullptr);
    EXPECT(pSetMapBounds != nullptr);
    EXPECT(pSubmitBlastStamps != nullptr);
    EXPECT(pClearBlastMask != nullptr);
    EXPECT(pSaveBlastMask != nullptr);
    EXPECT(pLoadBlastMask != nullptr);

    // Bridge exports must operate lock-free before DirectDraw initialization and report 0 when CSM is not ready.
    if (pSetSceneMode && pSetPassTag && pIsCsmActive && pShouldSkipShadowRtt &&
        pMarkWorldGeoEnd && pMarkWorldEnd && pSubmitLight && pSubmitLootMarkers &&
        pSetSimTime && pSubmitGrassBenders && pSetMapBounds && pSubmitBlastStamps &&
        pClearBlastMask && pSaveBlastMask && pLoadBlastMask) {
        pSetSceneMode(static_cast<uint32_t>(bw::dx7_bridge::SceneMode::Mission));
        pSetPassTag(static_cast<uint32_t>(bw::dx7_bridge::PassTag::LandscapeTerrain));
        EXPECT(pIsCsmActive() == 0u);
        EXPECT(pShouldSkipShadowRtt() == 0u);
        pSetSimTime(42.25f);
        BwDx7GrassBender testBender{{5.0f, 6.0f, 1.0f}, 2.50f, 1.00f, bw::dx7_bridge::kGrassBenderFlagVehicle};
        pSubmitGrassBenders(&testBender, 1u);
        pSubmitGrassBenders(nullptr, 0u);
        pSetSimTime(0.0f);
        pSetMapBounds(256.0f, 256.0f);
        BwDx7BlastStamp testStamp{{12.0f, 24.0f}, 3.5f, 0.9f, 77u, bw::dx7_bridge::kBlastStampFlagFire};
        pSubmitBlastStamps(&testStamp, 1u);
        pSubmitBlastStamps(nullptr, 0u);
        pClearBlastMask();
        EXPECT(pSaveBlastMask(L"dummy.bwscorch") == 0u);
        EXPECT(pLoadBlastMask(L"dummy.bwscorch") == 0u);
        pMarkWorldGeoEnd();
        pMarkWorldEnd();
        BwDx7DynamicLight testLight{};
        testLight.type = bw::dx7_bridge::kDynamicLightTypePoint;
        testLight.pos[0] = 10.0f;
        testLight.radius = 8.0f;
        testLight.color[0] = 1.0f;
        testLight.intensity = 1.0f;
        pSubmitLight(&testLight);
        pSubmitLight(nullptr);
        BwDx7LootMarker testMarker{{1.0f, 2.0f, 3.0f}, bw::dx7_bridge::kLootMarkerKindCrate};
        pSubmitLootMarkers(&testMarker, 1u);
        pSubmitLootMarkers(nullptr, 0u);
        pSetPassTag(static_cast<uint32_t>(bw::dx7_bridge::PassTag::Default));
        pSetSceneMode(static_cast<uint32_t>(bw::dx7_bridge::SceneMode::Unknown));
    }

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

// ---------------------------------------------------------------------------
// Pixel Formats, Depth Formats & DDCKEY_SRCBLT Colorkey Conversion
// ---------------------------------------------------------------------------

void TestPixelFormatsAndColorKey() {
    using namespace bw::dx7;

    const PixelFormat allFormats[] = {
        PixelFormat::R5G6B5,
        PixelFormat::X1R5G5B5,
        PixelFormat::A1R5G5B5,
        PixelFormat::A4R4G4B4,
        PixelFormat::R8G8B8,
        PixelFormat::B8G8R8,
        PixelFormat::X8R8G8B8,
        PixelFormat::A8R8G8B8,
        PixelFormat::Z16,
        PixelFormat::Z24,
        PixelFormat::Z24X8,
        PixelFormat::Z32,
    };

    for (PixelFormat fmt : allFormats) {
        const DDPIXELFORMAT pf = MakePixelFormat(fmt);
        EXPECT(pf.dwSize == sizeof(DDPIXELFORMAT));
        EXPECT(IdentifyPixelFormat(pf) == fmt);
        EXPECT(PixelFormatBytesPerPixel(fmt) >= 2u);
        EXPECT(PixelFormatToDxgi(fmt) != DXGI_FORMAT_UNKNOWN);
        // Pitch alignment to 4 bytes for odd width 3.
        EXPECT((ComputeAlignedPitch(3u, fmt) % 4u) == 0u);
        EXPECT(ComputeAlignedPitch(3u, fmt) >= 3u * PixelFormatBytesPerPixel(fmt));
    }

    // Verify RGBA8 round-trip accuracy for all color formats.
    const PixelFormat colorFormats[] = {
        PixelFormat::R5G6B5,
        PixelFormat::X1R5G5B5,
        PixelFormat::A1R5G5B5,
        PixelFormat::A4R4G4B4,
        PixelFormat::R8G8B8,
        PixelFormat::B8G8R8,
        PixelFormat::X8R8G8B8,
        PixelFormat::A8R8G8B8,
    };

    const Rgba8 testColors[] = {
        {0, 0, 0, 255},
        {255, 255, 255, 255},
        {255, 0, 0, 255},
        {0, 255, 0, 255},
        {0, 0, 255, 255},
        {255, 0, 255, 255},
        {170, 85, 255, 136},
        {16, 32, 48, 0},
    };

    for (PixelFormat fmt : colorFormats) {
        const DDPIXELFORMAT pf = MakePixelFormat(fmt);
        const uint32_t w = 8u;
        const uint32_t h = 1u;
        const uint32_t pitch = ComputeAlignedPitch(w, fmt);
        std::vector<uint8_t> nativeBuf(pitch * h, 0u);
        std::vector<uint8_t> srcRgba(w * 4u);
        std::vector<uint8_t> dstRgba(w * 4u);

        for (uint32_t i = 0; i < w; ++i) {
            srcRgba[i * 4 + 0] = testColors[i].r;
            srcRgba[i * 4 + 1] = testColors[i].g;
            srcRgba[i * 4 + 2] = testColors[i].b;
            srcRgba[i * 4 + 3] = testColors[i].a;
        }

        SurfaceBufferView dstView{nativeBuf.data(), w, h, pitch, fmt, pf};
        EXPECT(ConvertFromRgba8(srcRgba.data(), w * 4u, dstView));

        ConstSurfaceBufferView srcView{nativeBuf.data(), w, h, pitch, fmt, pf};
        EXPECT(ConvertToRgba8(srcView, dstRgba.data(), w * 4u, nullptr));

        // Primaries (indices 0..5) must round-trip with exact channel fidelity.
        for (uint32_t i = 0; i < 6; ++i) {
            EXPECT(dstRgba[i * 4 + 0] == testColors[i].r);
            EXPECT(dstRgba[i * 4 + 1] == testColors[i].g);
            EXPECT(dstRgba[i * 4 + 2] == testColors[i].b);
            EXPECT(dstRgba[i * 4 + 3] == 255u);
        }

        // Alpha handling on index 7 (alpha=0) and index 6 (alpha=136).
        if (HasAlphaChannel(fmt)) {
            EXPECT(dstRgba[7 * 4 + 3] == 0u);
            if (fmt == PixelFormat::A8R8G8B8) {
                EXPECT(dstRgba[6 * 4 + 3] == 136u);
            } else if (fmt == PixelFormat::A4R4G4B4) {
                EXPECT(dstRgba[6 * 4 + 3] == 136u); // 8 * 17 == 136 exact
            } else if (fmt == PixelFormat::A1R5G5B5) {
                EXPECT(dstRgba[6 * 4 + 3] == 255u);
            }
        } else {
            EXPECT(dstRgba[7 * 4 + 3] == 255u);
        }

        // Test DDCKEY_SRCBLT with 0xFFFFFFFF (white, exact bit-mask match even on 16-bit & X8R8G8B8).
        DDCOLORKEY whiteKey{0xFFFFFFFFu, 0xFFFFFFFFu};
        EXPECT(ConvertToRgba8(srcView, dstRgba.data(), w * 4u, &whiteKey));
        EXPECT(dstRgba[1 * 4 + 3] == 0u);   // white matched -> alpha 0
        EXPECT(dstRgba[0 * 4 + 3] == 255u); // black untouched
        EXPECT(dstRgba[2 * 4 + 3] == 255u); // red untouched

        // Test DDCKEY_SRCBLT with 0x00000000 (black).
        DDCOLORKEY blackKey{0u, 0u};
        EXPECT(ConvertToRgba8(srcView, dstRgba.data(), w * 4u, &blackKey));
        EXPECT(dstRgba[0 * 4 + 3] == 0u);   // black matched -> alpha 0
        EXPECT(dstRgba[1 * 4 + 3] == 255u); // white untouched
    }

    // Color-space range colorkey test on R5G6B5.
    {
        const DDPIXELFORMAT pf565 = MakePixelFormat(PixelFormat::R5G6B5);
        // Magenta (31, 0, 31) = 0xF81F; near-magenta (30, 1, 30) = (30<<11)|(1<<5)|30 = 0xF03E.
        const DDCOLORKEY rangeKey{(30u << 11) | (0u << 5) | 30u, (31u << 11) | (2u << 5) | 31u};
        const Rgba8 hit = RawPixelToRgba8((30u << 11) | (1u << 5) | 30u, PixelFormat::R5G6B5, pf565, &rangeKey);
        const Rgba8 miss = RawPixelToRgba8((15u << 11) | (31u << 5) | 15u, PixelFormat::R5G6B5, pf565, &rangeKey);
        EXPECT(hit.a == 0u);
        EXPECT(miss.a == 255u);
    }

    // Depth formats Z16, Z24, Z24X8, Z32 -> RGBA8 -> Depth round-trip + high-precision Z-to-Z.
    const PixelFormat depthFormats[] = {
        PixelFormat::Z16,
        PixelFormat::Z24,
        PixelFormat::Z24X8,
        PixelFormat::Z32,
    };
    for (PixelFormat zfmt : depthFormats) {
        const DDPIXELFORMAT pf = MakePixelFormat(zfmt);
        const uint8_t levels[4] = {0, 64, 128, 255};
        std::vector<uint8_t> srcRgba(16, 255u);
        for (int i = 0; i < 4; ++i) {
            srcRgba[i * 4 + 0] = levels[i];
            srcRgba[i * 4 + 1] = levels[i];
            srcRgba[i * 4 + 2] = levels[i];
            srcRgba[i * 4 + 3] = 255u;
        }
        const uint32_t pitch = ComputeAlignedPitch(4u, zfmt);
        std::vector<uint8_t> zbuf(pitch, 0u);
        SurfaceBufferView zDst{zbuf.data(), 4u, 1u, pitch, zfmt, pf};
        EXPECT(ConvertFromRgba8(srcRgba.data(), 16u, zDst));

        std::vector<uint8_t> outRgba(16, 0u);
        ConstSurfaceBufferView zSrc{zbuf.data(), 4u, 1u, pitch, zfmt, pf};
        EXPECT(ConvertToRgba8(zSrc, outRgba.data(), 16u, nullptr));
        for (int i = 0; i < 4; ++i) {
            EXPECT(outRgba[i * 4 + 0] == levels[i]);
            EXPECT(outRgba[i * 4 + 1] == levels[i]);
            EXPECT(outRgba[i * 4 + 2] == levels[i]);
            EXPECT(outRgba[i * 4 + 3] == 255u);
        }
    }

    // Exact Z16 -> Z24 -> Z32 -> Z16 depth normalization round-trip.
    {
        const DDPIXELFORMAT pf16 = MakePixelFormat(PixelFormat::Z16);
        const DDPIXELFORMAT pf24 = MakePixelFormat(PixelFormat::Z24);
        const DDPIXELFORMAT pf32 = MakePixelFormat(PixelFormat::Z32);
        const uint32_t sampleZ16[] = {0x0000u, 0x0001u, 0x4000u, 0x8000u, 0xBEEFu, 0xFFFFu};
        for (uint32_t z16 : sampleZ16) {
            const uint32_t n32 = RawDepthToNormalized32(z16, PixelFormat::Z16, pf16);
            const uint32_t z24 = Normalized32ToRawDepth(n32, PixelFormat::Z24, pf24);
            const uint32_t n32b = RawDepthToNormalized32(z24, PixelFormat::Z24, pf24);
            const uint32_t z32 = Normalized32ToRawDepth(n32b, PixelFormat::Z32, pf32);
            const uint32_t back16 = Normalized32ToRawDepth(z32, PixelFormat::Z16, pf16);
            EXPECT(back16 == z16);
        }
    }
}

// ---------------------------------------------------------------------------
// Software Blt: Copy, Stretch (Nearest & Bilinear), Format Convert, ColorFill,
// DepthFill, ColorKey, Mirror, ASYNC flag, and Primary Clipping
// ---------------------------------------------------------------------------

void TestSurfaceBlt() {
    using namespace bw::dx7;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;
    EXPECT(dd7->SetDisplayMode(640, 480, 32, 60, 0) == kDD_OK);

    auto createColorSurf = [&](DWORD w, DWORD h, PixelFormat fmt) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 d{};
        d.dwSize = sizeof(d);
        d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        d.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_SYSTEMMEMORY;
        d.dwWidth = w;
        d.dwHeight = h;
        d.ddpfPixelFormat = MakePixelFormat(fmt);
        IDirectDrawSurface7* s = nullptr;
        EXPECT(dd7->CreateSurface(&d, &s, nullptr) == kDD_OK);
        return s;
    };

    // 1. DDBLT_COLORFILL + format conversion Blt (X8R8G8B8 -> R5G6B5 -> A8R8G8B8).
    IDirectDrawSurface7* s32 = createColorSurf(16, 16, PixelFormat::X8R8G8B8);
    IDirectDrawSurface7* s16 = createColorSurf(16, 16, PixelFormat::R5G6B5);
    IDirectDrawSurface7* sArg = createColorSurf(16, 16, PixelFormat::A8R8G8B8);
    EXPECT(s32 && s16 && sArg);

    if (s32 && s16 && sArg) {
        DDBLTFX fx{};
        fx.dwSize = sizeof(fx);
        fx.dwFillColor = 0x00FF0000u; // Pure red in X8R8G8B8
        EXPECT(s32->Blt(nullptr, nullptr, nullptr, kDDBLT_COLORFILL | kDDBLT_WAIT, &fx) == kDD_OK);

        // Convert X8R8G8B8 -> R5G6B5 with DDBLT_WAIT | DDBLT_ASYNC (0x01000200).
        EXPECT(s16->Blt(nullptr, s32, nullptr, kDDBLT_WAIT | kDDBLT_ASYNC, nullptr) == kDD_OK);

        DDSURFACEDESC2 ld{};
        ld.dwSize = sizeof(ld);
        EXPECT(s16->Lock(nullptr, &ld, kDDLOCK_READONLY, nullptr) == kDD_OK);
        const uint16_t px16 = *reinterpret_cast<const uint16_t*>(ld.lpSurface);
        EXPECT(px16 == 0xF800u); // Pure red in R5G6B5
        EXPECT(s16->Unlock(nullptr) == kDD_OK);

        // Convert R5G6B5 -> A8R8G8B8.
        EXPECT(sArg->Blt(nullptr, s16, nullptr, kDDBLT_WAIT, nullptr) == kDD_OK);
        ld = {};
        ld.dwSize = sizeof(ld);
        EXPECT(sArg->Lock(nullptr, &ld, kDDLOCK_READONLY, nullptr) == kDD_OK);
        const uint32_t px32 = *reinterpret_cast<const uint32_t*>(ld.lpSurface);
        EXPECT(px32 == 0xFFFF0000u);
        EXPECT(sArg->Unlock(nullptr) == kDD_OK);
    }

    // 2. DDBLT_KEYSRC + DDBLT_KEYSRCOVERRIDE (transparent magenta leaves destination green).
    if (s32 && sArg) {
        DDBLTFX fillGreen{};
        fillGreen.dwSize = sizeof(fillGreen);
        fillGreen.dwFillColor = 0xFF00FF00u;
        EXPECT(sArg->Blt(nullptr, nullptr, nullptr, kDDBLT_COLORFILL, &fillGreen) == kDD_OK);

        // Fill s32 with magenta, set top-left 4x4 to blue.
        DDBLTFX fillMagenta{};
        fillMagenta.dwSize = sizeof(fillMagenta);
        fillMagenta.dwFillColor = 0x00FF00FFu;
        EXPECT(s32->Blt(nullptr, nullptr, nullptr, kDDBLT_COLORFILL, &fillMagenta) == kDD_OK);

        RECT blueRect{0, 0, 4, 4};
        DDBLTFX fillBlue{};
        fillBlue.dwSize = sizeof(fillBlue);
        fillBlue.dwFillColor = 0x000000FFu;
        EXPECT(s32->Blt(&blueRect, nullptr, nullptr, kDDBLT_COLORFILL, &fillBlue) == kDD_OK);

        DDCOLORKEY ck{0x00FF00FFu, 0x00FF00FFu};
        EXPECT(s32->SetColorKey(kDDCKEY_SRCBLT, &ck) == kDD_OK);
        EXPECT(sArg->Blt(nullptr, s32, nullptr, kDDBLT_WAIT | kDDBLT_KEYSRC, nullptr) == kDD_OK);

        DDSURFACEDESC2 ld{};
        ld.dwSize = sizeof(ld);
        EXPECT(sArg->Lock(nullptr, &ld, kDDLOCK_READONLY, nullptr) == kDD_OK);
        const auto* base = static_cast<const uint8_t*>(ld.lpSurface);
        const uint32_t p00 = *reinterpret_cast<const uint32_t*>(base);
        const uint32_t p88 = *reinterpret_cast<const uint32_t*>(base + 8 * ld.lPitch + 8 * 4);
        EXPECT(p00 == 0xFF0000FFu); // Blue copied
        EXPECT(p88 == 0xFF00FF00u); // Magenta skipped -> green preserved
        EXPECT(sArg->Unlock(nullptr) == kDD_OK);
    }

    // 3. Nearest & Bilinear stretch Blt (2x2 -> 4x4 and 4x4 -> 2x2 downsample).
    {
        IDirectDrawSurface7* small2 = createColorSurf(2, 2, PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* big4 = createColorSurf(4, 4, PixelFormat::A8R8G8B8);
        if (small2 && big4) {
            DDSURFACEDESC2 ld{};
            ld.dwSize = sizeof(ld);
            EXPECT(small2->Lock(nullptr, &ld, kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
            auto* b = static_cast<uint8_t*>(ld.lpSurface);
            reinterpret_cast<uint32_t*>(b)[0] = 0xFFFF0000u; // (0,0) Red
            reinterpret_cast<uint32_t*>(b)[1] = 0xFF0000FFu; // (1,0) Blue
            reinterpret_cast<uint32_t*>(b + ld.lPitch)[0] = 0xFFFF0000u;
            reinterpret_cast<uint32_t*>(b + ld.lPitch)[1] = 0xFF0000FFu;
            EXPECT(small2->Unlock(nullptr) == kDD_OK);

            // Stretch via IDirectDrawSurface7::Blt (uses bilinear for color stretch without colorkey).
            EXPECT(big4->Blt(nullptr, small2, nullptr, kDDBLT_WAIT, nullptr) == kDD_OK);
            ld = {};
            ld.dwSize = sizeof(ld);
            EXPECT(big4->Lock(nullptr, &ld, kDDLOCK_READONLY, nullptr) == kDD_OK);
            const auto* row0 = reinterpret_cast<const uint32_t*>(ld.lpSurface);
            EXPECT(row0[0] == 0xFFFF0000u); // Left edge pure red
            EXPECT(row0[3] == 0xFF0000FFu); // Right edge pure blue
            // Middle pixel (1) is interpolated between red and blue.
            const uint8_t midR = static_cast<uint8_t>((row0[1] >> 16) & 0xFFu);
            const uint8_t midB = static_cast<uint8_t>(row0[1] & 0xFFu);
            EXPECT(midR > 150u && midB > 40u);
            EXPECT(big4->Unlock(nullptr) == kDD_OK);

            // Also verify explicit Nearest stretch via SoftwareBlt directly.
            std::vector<uint32_t> srcPix = {0xFFFF0000u, 0xFF0000FFu, 0xFF00FF00u, 0xFFFFFFFFu};
            std::vector<uint32_t> dstPix(16, 0u);
            const DDPIXELFORMAT pf32 = MakePixelFormat(PixelFormat::A8R8G8B8);
            ConstSurfaceBufferView sv{srcPix.data(), 2, 2, 8, PixelFormat::A8R8G8B8, pf32};
            SurfaceBufferView dv{dstPix.data(), 4, 4, 16, PixelFormat::A8R8G8B8, pf32};
            SoftwareBltParams bp{};
            bp.srcRect = {0, 0, 2, 2};
            bp.dstRect = {0, 0, 4, 4};
            bp.filter = BltFilter::Nearest;
            EXPECT(SoftwareBlt(dv, sv, bp));
            EXPECT(dstPix[0] == 0xFFFF0000u && dstPix[1] == 0xFFFF0000u);
            EXPECT(dstPix[2] == 0xFF0000FFu && dstPix[3] == 0xFF0000FFu);
            EXPECT(dstPix[12] == 0xFF00FF00u && dstPix[15] == 0xFFFFFFFFu);

            // Mirror left-right test via DDBLT_DDFX.
            DDBLTFX mfx{};
            mfx.dwSize = sizeof(mfx);
            mfx.dwDDFX = kDDBLTFX_MIRRORLEFTRIGHT;
            EXPECT(big4->Blt(nullptr, small2, nullptr, kDDBLT_WAIT | kDDBLT_DDFX, &mfx) == kDD_OK);
            ld = {};
            ld.dwSize = sizeof(ld);
            EXPECT(big4->Lock(nullptr, &ld, kDDLOCK_READONLY, nullptr) == kDD_OK);
            const auto* mrow = reinterpret_cast<const uint32_t*>(ld.lpSurface);
            EXPECT(mrow[0] == 0xFF0000FFu); // Mirrored: blue now on left
            EXPECT(mrow[3] == 0xFFFF0000u); // Mirrored: red now on right
            EXPECT(big4->Unlock(nullptr) == kDD_OK);
        }
        if (big4) big4->Release();
        if (small2) small2->Release();
    }

    // 4. Overlapping self-Blt on same surface.
    if (sArg) {
        DDBLTFX fillBlack{};
        fillBlack.dwSize = sizeof(fillBlack);
        fillBlack.dwFillColor = 0xFF000000u;
        EXPECT(sArg->Blt(nullptr, nullptr, nullptr, kDDBLT_COLORFILL, &fillBlack) == kDD_OK);

        RECT topRect{0, 0, 8, 4};
        DDBLTFX fillWhite{};
        fillWhite.dwSize = sizeof(fillWhite);
        fillWhite.dwFillColor = 0xFFFFFFFFu;
        EXPECT(sArg->Blt(&topRect, nullptr, nullptr, kDDBLT_COLORFILL, &fillWhite) == kDD_OK);

        RECT shiftedDst{0, 2, 8, 6};
        EXPECT(sArg->Blt(&shiftedDst, sArg, &topRect, kDDBLT_WAIT, nullptr) == kDD_OK);
        DDSURFACEDESC2 ld{};
        ld.dwSize = sizeof(ld);
        EXPECT(sArg->Lock(nullptr, &ld, kDDLOCK_READONLY, nullptr) == kDD_OK);
        const auto* base = static_cast<const uint8_t*>(ld.lpSurface);
        EXPECT(*reinterpret_cast<const uint32_t*>(base + 5 * ld.lPitch) == 0xFFFFFFFFu);
        EXPECT(sArg->Unlock(nullptr) == kDD_OK);
    }

    // 5. Primary surface clipped Blt (partially off-screen windowed present).
    {
        DDSURFACEDESC2 pd{};
        pd.dwSize = sizeof(pd);
        pd.dwFlags = kDDSD_CAPS;
        pd.ddsCaps.dwCaps = kDDSCAPS_PRIMARYSURFACE;
        IDirectDrawSurface7* primary = nullptr;
        EXPECT(dd7->CreateSurface(&pd, &primary, nullptr) == kDD_OK);
        if (primary && s32) {
            DDBLTFX fillCyan{};
            fillCyan.dwSize = sizeof(fillCyan);
            fillCyan.dwFillColor = 0x0000FFFFu;
            EXPECT(s32->Blt(nullptr, nullptr, nullptr, kDDBLT_COLORFILL, &fillCyan) == kDD_OK);

            RECT partialOffscreen{-8, -8, 8, 8};
            EXPECT(primary->Blt(&partialOffscreen, s32, nullptr, kDDBLT_WAIT | kDDBLT_ASYNC, nullptr) == kDD_OK);
            RECT fullyOffscreen{-32, -32, -16, -16};
            EXPECT(primary->Blt(&fullyOffscreen, s32, nullptr, kDDBLT_WAIT | kDDBLT_ASYNC, nullptr) == kDD_OK);
            primary->Release();
        }
    }

    if (sArg) sArg->Release();
    if (s16) s16->Release();
    if (s32) s32->Release();
    dd7->Release();

    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
}

// ---------------------------------------------------------------------------
// Surface Lock/Unlock (sub-rect + dirty gen), SetColorKey, PrivateData,
// PageLock/PageUnlock, and EnumSurfaces
// ---------------------------------------------------------------------------

struct DummyComObject final : public IUnknown {
    std::atomic<LONG> refs{1};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (bw::dx7::GuidEquals(riid, bw::dx7::kIID_IUnknown)) {
            *ppv = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG r = refs.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return static_cast<ULONG>(r);
    }
};

void TestSurfaceLifecycleAndMetadata() {
    using namespace bw::dx7;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    // Odd width 5x3 R5G6B5 -> pitch aligned to 12 bytes.
    DDSURFACEDESC2 desc{};
    desc.dwSize = sizeof(desc);
    desc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    desc.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_VIDEOMEMORY;
    desc.ddsCaps.dwCaps2 = kDDSCAPS2_TEXTUREMANAGE;
    desc.dwWidth = 5;
    desc.dwHeight = 3;
    desc.ddpfPixelFormat = MakePixelFormat(PixelFormat::R5G6B5);

    IDirectDrawSurface7* surf = nullptr;
    EXPECT(dd7->CreateSurface(&desc, &surf, nullptr) == kDD_OK);
    EXPECT(surf != nullptr);
    if (!surf) {
        dd7->Release();
        return;
    }

    Dx7Surface* impl = Dx7Surface::FromInterface(surf);
    EXPECT(impl != nullptr);
    EXPECT(impl->GetPitch() == 12u);

    const uint64_t gen0 = impl->GetDirtyGeneration();

    // Sub-rect Lock(WRITEONLY) -> writes to (2, 1) -> Unlock increments dirtyGen.
    RECT subRect{2, 1, 5, 3};
    DDSURFACEDESC2 ld{};
    ld.dwSize = sizeof(ld);
    EXPECT(surf->Lock(&subRect, &ld, kDDLOCK_WRITEONLY | kDDLOCK_WAIT, nullptr) == kDD_OK);
    EXPECT(ld.lPitch == 12);
    // Double-lock on same thread returns DDERR_SURFACEBUSY.
    DDSURFACEDESC2 ld2{};
    ld2.dwSize = sizeof(ld2);
    EXPECT(surf->Lock(nullptr, &ld2, kDDLOCK_WAIT, nullptr) == kDDERR_SURFACEBUSY);
    *reinterpret_cast<uint16_t*>(ld.lpSurface) = 0x07E0u; // Green at (2, 1)
    EXPECT(surf->Unlock(&subRect) == kDD_OK);
    EXPECT(surf->Unlock(nullptr) == kDDERR_NOTLOCKED);

    const uint64_t gen1 = impl->GetDirtyGeneration();
    EXPECT(gen1 > gen0);

    // Read-only Lock/Unlock verifies written pixel and does NOT increment dirtyGen.
    ld = {};
    ld.dwSize = sizeof(ld);
    EXPECT(surf->Lock(nullptr, &ld, kDDLOCK_READONLY | kDDLOCK_WAIT, nullptr) == kDD_OK);
    const auto* fullBase = static_cast<const uint8_t*>(ld.lpSurface);
    const uint16_t readBack = *reinterpret_cast<const uint16_t*>(fullBase + 1 * ld.lPitch + 2 * 2);
    EXPECT(readBack == 0x07E0u);
    EXPECT(surf->Unlock(nullptr) == kDD_OK);
    EXPECT(impl->GetDirtyGeneration() == gen1);

    // SetColorKey increments dirtyGen, and nullptr clears it + increments dirtyGen.
    DDCOLORKEY ck{0x07E0u, 0x07E0u};
    EXPECT(surf->SetColorKey(kDDCKEY_SRCBLT, &ck) == kDD_OK);
    const uint64_t gen2 = impl->GetDirtyGeneration();
    EXPECT(gen2 > gen1);

    DDCOLORKEY queriedCk{};
    EXPECT(surf->GetColorKey(kDDCKEY_SRCBLT, &queriedCk) == kDD_OK);
    EXPECT(queriedCk.dwColorSpaceLowValue == 0x07E0u && queriedCk.dwColorSpaceHighValue == 0x07E0u);

    std::vector<uint8_t> rgba;
    uint32_t outW = 0, outH = 0;
    uint64_t outGen = 0;
    EXPECT(impl->CopyPixelsAsRgba8(rgba, outW, outH, outGen));
    EXPECT(outW == 5u && outH == 3u && outGen == gen2);
    // Pixel (2, 1) matched colorkey 0x07E0 -> alpha 0!
    EXPECT(rgba[(1 * 5 + 2) * 4 + 3] == 0u);
    EXPECT(rgba[0 * 4 + 3] == 255u);

    // Clear colorkey with nullptr.
    EXPECT(surf->SetColorKey(kDDCKEY_SRCBLT, nullptr) == kDD_OK);
    const uint64_t gen3 = impl->GetDirtyGeneration();
    EXPECT(gen3 > gen2);
    EXPECT(surf->GetColorKey(kDDCKEY_SRCBLT, &queriedCk) == kDDERR_NOCOLORKEY);

    // PageLock / PageUnlock.
    EXPECT(surf->PageUnlock(0) == kDDERR_NOTPAGELOCKED);
    EXPECT(surf->PageLock(0) == kDD_OK);
    EXPECT(surf->PageLock(0) == kDD_OK);
    EXPECT(surf->PageUnlock(0) == kDD_OK);
    EXPECT(surf->PageUnlock(0) == kDD_OK);
    EXPECT(surf->PageUnlock(0) == kDDERR_NOTPAGELOCKED);

    // SetPrivateData / GetPrivateData / FreePrivateData (raw blob + IUnknown).
    const GUID kTagBytes = {0x11111111, 0x2222, 0x3333, {1, 2, 3, 4, 5, 6, 7, 8}};
    const GUID kTagUnk = {0xAAAAAAAA, 0xBBBB, 0xCCCC, {8, 7, 6, 5, 4, 3, 2, 1}};
    const char payload[] = "SoA-BW-Private-Data";
    EXPECT(surf->SetPrivateData(kTagBytes, const_cast<char*>(payload), static_cast<DWORD>(sizeof(payload)), 0) == kDD_OK);

    DWORD sz = 4;
    char smallBuf[4]{};
    EXPECT(surf->GetPrivateData(kTagBytes, smallBuf, &sz) == kDDERR_MOREDATA);
    EXPECT(sz == sizeof(payload));

    char fullBuf[64]{};
    DWORD fullSz = sizeof(fullBuf);
    EXPECT(surf->GetPrivateData(kTagBytes, fullBuf, &fullSz) == kDD_OK);
    EXPECT(fullSz == sizeof(payload) && std::strcmp(fullBuf, payload) == 0);
    EXPECT(surf->FreePrivateData(kTagBytes) == kDD_OK);
    EXPECT(surf->GetPrivateData(kTagBytes, fullBuf, &fullSz) == kDDERR_NOTFOUND);

    auto* dummyUnk = new DummyComObject();
    EXPECT(surf->SetPrivateData(kTagUnk, dummyUnk, sizeof(IUnknown*), kDDSPD_IUNKNOWNPOINTER) == kDD_OK);
    EXPECT(dummyUnk->refs.load() == 2);

    IUnknown* fetchedUnk = nullptr;
    DWORD unkSz = sizeof(IUnknown*);
    EXPECT(surf->GetPrivateData(kTagUnk, &fetchedUnk, &unkSz) == kDD_OK);
    EXPECT(fetchedUnk == dummyUnk && dummyUnk->refs.load() == 3);
    fetchedUnk->Release();
    EXPECT(surf->FreePrivateData(kTagUnk) == kDD_OK);
    EXPECT(dummyUnk->refs.load() == 1);
    EXPECT(dummyUnk->Release() == 0);

    // EnumSurfaces (ALL, MATCH, cancel, and re-entrant CreateSurface inside callback).
    struct EnumCtx {
        IDirectDraw7* dd;
        int count = 0;
        bool createdExtra = false;
        IDirectDrawSurface7* extraSurf = nullptr;
    } ectx{dd7};

    auto enumCb = [](IDirectDrawSurface7* s, DDSURFACEDESC2* d, LPVOID raw) -> HRESULT {
        auto* c = static_cast<EnumCtx*>(raw);
        ++c->count;
        if (!c->createdExtra && d->dwWidth == 5u) {
            c->createdExtra = true;
            DDSURFACEDESC2 extra{};
            extra.dwSize = sizeof(extra);
            extra.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT;
            extra.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN;
            extra.dwWidth = 8;
            extra.dwHeight = 8;
            // Must NOT deadlock registry mutex.
            c->dd->CreateSurface(&extra, &c->extraSurf, nullptr);
        }
        s->Release();
        return static_cast<HRESULT>(kDDENUMRET_OK);
    };

    EXPECT(dd7->EnumSurfaces(kDDENUMSURFACES_DOESEXIST | kDDENUMSURFACES_ALL, nullptr, &ectx, enumCb) == kDD_OK);
    EXPECT(ectx.count == 1 && ectx.extraSurf != nullptr);

    // Filtered MATCH for width == 8.
    DDSURFACEDESC2 matchFilter{};
    matchFilter.dwSize = sizeof(matchFilter);
    matchFilter.dwFlags = kDDSD_WIDTH;
    matchFilter.dwWidth = 8;
    int matchCount = 0;
    auto matchCb = [](IDirectDrawSurface7* s, DDSURFACEDESC2* d, LPVOID raw) -> HRESULT {
        auto* cnt = static_cast<int*>(raw);
        if (d->dwWidth == 8u) ++(*cnt);
        s->Release();
        return static_cast<HRESULT>(kDDENUMRET_OK);
    };
    EXPECT(dd7->EnumSurfaces(kDDENUMSURFACES_DOESEXIST | kDDENUMSURFACES_MATCH, &matchFilter, &matchCount, matchCb) == kDD_OK);
    EXPECT(matchCount == 1);

    if (ectx.extraSurf) ectx.extraSurf->Release();
    surf->Release();
    dd7->Release();

    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
}

// ---------------------------------------------------------------------------
// Mipmap Chains, Primary/Backbuffer Flip Chain, Clipper & Z-Buffer Swap
// ---------------------------------------------------------------------------

void TestMipmapsFlipAndZBuffer() {
    using namespace bw::dx7;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;
    EXPECT(dd7->SetDisplayMode(640, 480, 32, 60, 0) == kDD_OK);

    // 1. Full 256x256 mipmap chain traversed via GetAttachedSurface(0x401000).
    {
        DDSURFACEDESC2 md{};
        md.dwSize = sizeof(md);
        md.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        md.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_MIPMAP | kDDSCAPS_COMPLEX;
        md.ddsCaps.dwCaps2 = kDDSCAPS2_TEXTUREMANAGE;
        md.dwWidth = 256;
        md.dwHeight = 256;
        md.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);

        IDirectDrawSurface7* mip0 = nullptr;
        EXPECT(dd7->CreateSurface(&md, &mip0, nullptr) == kDD_OK);
        EXPECT(mip0 != nullptr);

        if (mip0) {
            std::vector<IDirectDrawSurface7*> levels;
            levels.push_back(mip0);

            DDSCAPS2 searchCaps{};
            searchCaps.dwCaps = 0x00401000u; // DDSCAPS_MIPMAP | DDSCAPS_TEXTURE (exact soa.exe query)
            IDirectDrawSurface7* cur = mip0;
            uint32_t expectedDim = 256;
            for (int lvl = 0; lvl < 16; ++lvl) {
                DDSURFACEDESC2 q{};
                q.dwSize = sizeof(q);
                EXPECT(cur->GetSurfaceDesc(&q) == kDD_OK);
                EXPECT(q.dwWidth == expectedDim && q.dwHeight == expectedDim);
                EXPECT(q.dwMipMapCount == static_cast<DWORD>(9 - lvl));

                IDirectDrawSurface7* next = nullptr;
                const HRESULT hr = cur->GetAttachedSurface(&searchCaps, &next);
                if (expectedDim == 1u) {
                    EXPECT(hr == kDDERR_NOTFOUND);
                    break;
                }
                EXPECT(hr == kDD_OK && next != nullptr);
                if (!next) break;
                levels.push_back(next);
                cur = next;
                expectedDim >>= 1;
            }
            EXPECT(levels.size() == 9u);

            // Release root FIRST, then children in reverse order to verify shared chain lifetime (zero UAF, zero leaks).
            mip0->Release();
            for (size_t i = levels.size() - 1; i >= 1; --i) {
                levels[i]->Release();
            }
        }
        EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
    }

    // 2. Explicit dwMipMapCount = 3 on non-square 64x32 texture.
    {
        DDSURFACEDESC2 md{};
        md.dwSize = sizeof(md);
        md.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_MIPMAPCOUNT | kDDSD_PIXELFORMAT;
        md.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_MIPMAP | kDDSCAPS_COMPLEX;
        md.dwWidth = 64;
        md.dwHeight = 32;
        md.dwMipMapCount = 3;
        md.ddpfPixelFormat = MakePixelFormat(PixelFormat::R5G6B5);

        IDirectDrawSurface7* m0 = nullptr;
        EXPECT(dd7->CreateSurface(&md, &m0, nullptr) == kDD_OK);
        if (m0) {
            DDSCAPS2 req{};
            req.dwCaps = 0x00401000u;
            IDirectDrawSurface7* m1 = nullptr;
            IDirectDrawSurface7* m2 = nullptr;
            IDirectDrawSurface7* m3 = nullptr;
            EXPECT(m0->GetAttachedSurface(&req, &m1) == kDD_OK && m1 != nullptr);
            EXPECT(m1 && m1->GetAttachedSurface(&req, &m2) == kDD_OK && m2 != nullptr);
            EXPECT(m2 && m2->GetAttachedSurface(&req, &m3) == kDDERR_NOTFOUND);
            if (m2) {
                DDSURFACEDESC2 d2{};
                d2.dwSize = sizeof(d2);
                EXPECT(m2->GetSurfaceDesc(&d2) == kDD_OK);
                EXPECT(d2.dwWidth == 16u && d2.dwHeight == 8u);
                m2->Release();
            }
            if (m1) m1->Release();
            m0->Release();
        }
        EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
    }

    // 3. Primary + Backbuffer Flip Chain + Clipper + Z-buffer Attach / Delete / Swap.
    {
        DDSURFACEDESC2 pd{};
        pd.dwSize = sizeof(pd);
        pd.dwFlags = kDDSD_CAPS | kDDSD_BACKBUFFERCOUNT;
        pd.ddsCaps.dwCaps = kDDSCAPS_PRIMARYSURFACE | kDDSCAPS_FLIP | kDDSCAPS_COMPLEX | kDDSCAPS_3DDEVICE;
        pd.dwBackBufferCount = 1;

        IDirectDrawSurface7* primary = nullptr;
        EXPECT(dd7->CreateSurface(&pd, &primary, nullptr) == kDD_OK);
        EXPECT(primary != nullptr);

        // Attach clipper to primary.
        IDirectDrawClipper* clipper = nullptr;
        EXPECT(dd7->CreateClipper(0, &clipper, nullptr) == kDD_OK);
        if (primary && clipper) {
            EXPECT(clipper->SetHWnd(0, GetDesktopWindow()) == kDD_OK);
            EXPECT(primary->SetClipper(clipper) == kDD_OK);

            IDirectDrawClipper* gotClipper = nullptr;
            EXPECT(primary->GetClipper(&gotClipper) == kDD_OK && gotClipper == clipper);
            if (gotClipper) {
                DWORD clipSize = 0;
                EXPECT(gotClipper->GetClipList(nullptr, nullptr, &clipSize) == kDD_OK);
                EXPECT(clipSize >= sizeof(RGNDATAHEADER) + sizeof(RECT));
                gotClipper->Release();
            }
        }
        if (clipper) clipper->Release();

        if (primary) {
            DDSCAPS2 bbCaps{};
            bbCaps.dwCaps = kDDSCAPS_BACKBUFFER;
            IDirectDrawSurface7* back = nullptr;
            EXPECT(primary->GetAttachedSurface(&bbCaps, &back) == kDD_OK);
            EXPECT(back != nullptr);

            if (back) {
                // Fill backbuffer with yellow, Flip, verify primary now holds yellow.
                DDBLTFX fx{};
                fx.dwSize = sizeof(fx);
                fx.dwFillColor = 0x00FFFF00u;
                EXPECT(back->Blt(nullptr, nullptr, nullptr, kDDBLT_COLORFILL, &fx) == kDD_OK);
                EXPECT(primary->Flip(nullptr, kDDFLIP_WAIT | kDDFLIP_NOVSYNC) == kDD_OK);

                DDSURFACEDESC2 ld{};
                ld.dwSize = sizeof(ld);
                EXPECT(primary->Lock(nullptr, &ld, kDDLOCK_READONLY, nullptr) == kDD_OK);
                EXPECT(*reinterpret_cast<const uint32_t*>(ld.lpSurface) == 0x00FFFF00u);
                EXPECT(primary->Unlock(nullptr) == kDD_OK);

                // Create Z16 and Z24 Z-buffers, attach -> query -> detach -> swap.
                auto createZ = [&](PixelFormat zfmt) -> IDirectDrawSurface7* {
                    DDSURFACEDESC2 zd{};
                    zd.dwSize = sizeof(zd);
                    zd.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                    zd.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY;
                    zd.dwWidth = 640;
                    zd.dwHeight = 480;
                    zd.ddpfPixelFormat = MakePixelFormat(zfmt);
                    IDirectDrawSurface7* z = nullptr;
                    EXPECT(dd7->CreateSurface(&zd, &z, nullptr) == kDD_OK);
                    return z;
                };

                IDirectDrawSurface7* z16 = createZ(PixelFormat::Z16);
                IDirectDrawSurface7* z24 = createZ(PixelFormat::Z24);
                EXPECT(z16 && z24);

                if (z16 && z24) {
                    EXPECT(back->AddAttachedSurface(z16) == kDD_OK);
                    EXPECT(back->AddAttachedSurface(z24) == kDDERR_SURFACEALREADYATTACHED);
                    EXPECT(back->AddAttachedSurface(back) == kDDERR_CANNOTATTACHSURFACE);
                    EXPECT(z16->AddAttachedSurface(back) == kDDERR_CANNOTATTACHSURFACE); // cycle rejected

                    DDSCAPS2 zCaps{};
                    zCaps.dwCaps = kDDSCAPS_ZBUFFER;
                    IDirectDrawSurface7* queriedZ = nullptr;
                    EXPECT(back->GetAttachedSurface(&zCaps, &queriedZ) == kDD_OK && queriedZ == z16);
                    if (queriedZ) queriedZ->Release();

                    // Cannot detach implicit backbuffer.
                    EXPECT(primary->DeleteAttachedSurface(0, back) == kDDERR_CANNOTDETACHSURFACE);

                    // Detach Z16 and swap to Z24.
                    EXPECT(back->DeleteAttachedSurface(0, z16) == kDD_OK);
                    EXPECT(back->DeleteAttachedSurface(0, z16) == kDDERR_SURFACENOTATTACHED);
                    EXPECT(back->AddAttachedSurface(z24) == kDD_OK);

                    queriedZ = nullptr;
                    EXPECT(back->GetAttachedSurface(&zCaps, &queriedZ) == kDD_OK && queriedZ == z24);
                    if (queriedZ) queriedZ->Release();

                    // Release caller's Z24 ref while still attached to backbuffer (must stay alive until backbuffer dies).
                    z16->Release();
                    z24->Release();
                }
                back->Release();
            }
            primary->Release();
        }
        EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
    }

    dd7->Release();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
}

// ---------------------------------------------------------------------------
// Legacy Surface QI, Bink Compatibility & GetDeviceIdentifier pack(4) Guard
// ---------------------------------------------------------------------------

void TestLegacySurfaceAndBinkCompat() {
    using namespace bw::dx7;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    // 1. GetDeviceIdentifier #pragma pack(4) guard (must write at most 0x42C bytes).
    {
        struct alignas(8) PackedGuard {
            uint8_t payload[0x42C];
            uint32_t canary;
        };
        PackedGuard guard{};
        std::memset(guard.payload, 0xCC, sizeof(guard.payload));
        guard.canary = 0xDEADBEEFu;

        EXPECT(dd7->GetDeviceIdentifier(reinterpret_cast<DDDEVICEIDENTIFIER2*>(guard.payload), 0) == kDD_OK);
        EXPECT(guard.canary == 0xDEADBEEFu);
    }

    // 2. Bink surface creation, legacy QI (Surface1/2/3 vs Surface4/7), canonical IUnknown,
    //    and BinkDDSurfaceType GetPixelFormat/GetSurfaceDesc verification.
    DDSURFACEDESC2 td{};
    td.dwSize = sizeof(td);
    td.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    td.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_SYSTEMMEMORY;
    td.dwWidth = 256;
    td.dwHeight = 256;
    td.ddpfPixelFormat = MakePixelFormat(PixelFormat::R5G6B5);

    IDirectDrawSurface7* s7 = nullptr;
    EXPECT(dd7->CreateSurface(&td, &s7, nullptr) == kDD_OK);
    EXPECT(s7 != nullptr);
    if (s7) {
        IDirectDrawSurface* s1 = nullptr;
        IDirectDrawSurface* s2 = nullptr;
        IDirectDrawSurface* s3 = nullptr;
        IDirectDrawSurface7* s4 = nullptr;

        EXPECT(s7->QueryInterface(kIID_IDirectDrawSurface, reinterpret_cast<void**>(&s1)) == kDD_OK);
        EXPECT(s7->QueryInterface(kIID_IDirectDrawSurface2, reinterpret_cast<void**>(&s2)) == kDD_OK);
        EXPECT(s7->QueryInterface(kIID_IDirectDrawSurface3, reinterpret_cast<void**>(&s3)) == kDD_OK);
        EXPECT(s7->QueryInterface(kIID_IDirectDrawSurface4, reinterpret_cast<void**>(&s4)) == kDD_OK);

        // Tear-off distinction: Surface1/2/3 return legacy tear-off; Surface4/7 return IDirectDrawSurface7.
        EXPECT(s1 != nullptr && s1 == s2 && s2 == s3);
        EXPECT(s4 == s7);
        EXPECT(reinterpret_cast<void*>(s1) != reinterpret_cast<void*>(s7));

        // Canonical COM IUnknown identity across ALL tear-offs.
        IUnknown* u7 = nullptr;
        IUnknown* u1 = nullptr;
        IUnknown* u4 = nullptr;
        EXPECT(s7->QueryInterface(kIID_IUnknown, reinterpret_cast<void**>(&u7)) == S_OK);
        EXPECT(s1->QueryInterface(kIID_IUnknown, reinterpret_cast<void**>(&u1)) == S_OK);
        EXPECT(s4->QueryInterface(kIID_IUnknown, reinterpret_cast<void**>(&u4)) == S_OK);
        EXPECT(u7 != nullptr && u7 == u1 && u1 == u4);
        if (u7) u7->Release();
        if (u1) u1->Release();
        if (u4) u4->Release();

        // BinkDDSurfaceType checks GetPixelFormat (+0x54) and GetSurfaceDesc (+0x58) on both interfaces.
        DDPIXELFORMAT pf1{};
        pf1.dwSize = sizeof(pf1);
        EXPECT(s1->GetPixelFormat(&pf1) == kDD_OK);
        EXPECT(pf1.dwRGBBitCount == 16u && pf1.dwRBitMask == 0xF800u && pf1.dwGBitMask == 0x07E0u && pf1.dwBBitMask == 0x001Fu);

        DDSURFACEDESC d1{};
        d1.dwSize = sizeof(DDSURFACEDESC); // 0x6C
        EXPECT(s1->GetSurfaceDesc(&d1) == kDD_OK);
        EXPECT(d1.dwWidth == 256u && d1.dwHeight == 256u && d1.lPitch == 512);
        EXPECT(d1.ddpfPixelFormat.dwRBitMask == 0xF800u);

        // Legacy Lock(0x21 = WAIT | WRITEONLY) + Unlock(LPVOID) as called by Bink.
        DDSURFACEDESC ld1{};
        ld1.dwSize = sizeof(DDSURFACEDESC);
        EXPECT(s1->Lock(nullptr, &ld1, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
        EXPECT(ld1.lpSurface != nullptr && ld1.lPitch == 512);
        *reinterpret_cast<uint16_t*>(ld1.lpSurface) = 0x1234u;
        EXPECT(s1->Unlock(ld1.lpSurface) == kDD_OK);

        // Verify IDirectDrawSurface2/3 extra vtable slots (+0x94 PageLock, +0x98 PageUnlock).
        using PageLockLegacyFn = HRESULT(STDMETHODCALLTYPE*)(IDirectDrawSurface*, DWORD);
        EXPECT(GetVtableSlot<PageLockLegacyFn>(s3, 0x94)(s3, 0) == kDD_OK);
        EXPECT(GetVtableSlot<PageLockLegacyFn>(s3, 0x98)(s3, 0) == kDD_OK);

        if (s4) s4->Release();
        if (s3) s3->Release();
        if (s2) s2->Release();
        if (s1) s1->Release();
        s7->Release();
    }

    dd7->Release();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
}

// ---------------------------------------------------------------------------
// GDI GetDC / ReleaseDC DIB Sync Readback
// ---------------------------------------------------------------------------

void TestSurfaceGdiDc() {
    using namespace bw::dx7;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    const PixelFormat dcFormats[] = {
        PixelFormat::R5G6B5,
        PixelFormat::X8R8G8B8,
        PixelFormat::A8R8G8B8,
    };

    for (PixelFormat fmt : dcFormats) {
        DDSURFACEDESC2 d{};
        d.dwSize = sizeof(d);
        d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        d.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_SYSTEMMEMORY;
        d.dwWidth = 128;
        d.dwHeight = 32;
        d.ddpfPixelFormat = MakePixelFormat(fmt);

        IDirectDrawSurface7* surf = nullptr;
        EXPECT(dd7->CreateSurface(&d, &surf, nullptr) == kDD_OK);
        if (!surf) continue;

        Dx7Surface* impl = Dx7Surface::FromInterface(surf);
        const uint64_t genBefore = impl->GetDirtyGeneration();

        HDC hdc = nullptr;
        EXPECT(surf->GetDC(&hdc) == kDD_OK && hdc != nullptr);
        // Second GetDC while active must fail.
        HDC hdc2 = nullptr;
        EXPECT(surf->GetDC(&hdc2) == kDDERR_DCALREADYCREATED);

        // GetSurfaceFromDC must find this surface while DC is open.
        IDirectDrawSurface7* found = nullptr;
        EXPECT(dd7->GetSurfaceFromDC(hdc, &found) == kDD_OK && found == surf);
        if (found) found->Release();

        // Draw yellow text and a bright red bar via GDI.
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(255, 255, 0));
        TextOutA(hdc, 4, 4, "SOA BW TEST", 11);

        HBRUSH redBrush = CreateSolidBrush(RGB(255, 0, 0));
        RECT bar{100, 4, 120, 24};
        FillRect(hdc, &bar, redBrush);
        DeleteObject(redBrush);

        EXPECT(surf->ReleaseDC(hdc) == kDD_OK);
        EXPECT(impl->GetDirtyGeneration() > genBefore);

        found = nullptr;
        EXPECT(dd7->GetSurfaceFromDC(hdc, &found) == kDDERR_NOTFOUND);

        // Read back via CopyPixelsAsRgba8 and verify both GDI text pixels and red bar pixels synced.
        std::vector<uint8_t> rgba;
        uint32_t rw = 0, rh = 0;
        uint64_t rgen = 0;
        EXPECT(impl->CopyPixelsAsRgba8(rgba, rw, rh, rgen));

        int yellowTextPixels = 0;
        for (uint32_t y = 0; y < 24; ++y) {
            for (uint32_t x = 0; x < 96; ++x) {
                const uint8_t* p = &rgba[(y * rw + x) * 4];
                if (p[0] > 200 && p[1] > 200 && p[2] < 50) {
                    ++yellowTextPixels;
                }
            }
        }
        EXPECT(yellowTextPixels > 20);

        // Verify red bar center pixel (110, 14) and opaque alpha.
        const uint8_t* barPx = &rgba[(14 * rw + 110) * 4];
        EXPECT(barPx[0] == 255u && barPx[1] == 0u && barPx[2] == 0u && barPx[3] == 255u);

        surf->Release();
    }

    dd7->Release();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
}

// ---------------------------------------------------------------------------
// Multithreaded Stress Test modeling CDXAStateApp::LoadThread (0x645BB4)
// ---------------------------------------------------------------------------

void TestMultithreadedLoadThreadStress() {
    using namespace bw::dx7;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;
    EXPECT(dd7->SetDisplayMode(800, 600, 32, 60, 0) == kDD_OK);

    // Shared surface concurrently written with solid color tags and read by reader thread.
    DDSURFACEDESC2 sharedDesc{};
    sharedDesc.dwSize = sizeof(sharedDesc);
    sharedDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    sharedDesc.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_VIDEOMEMORY;
    sharedDesc.dwWidth = 32;
    sharedDesc.dwHeight = 32;
    sharedDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);

    IDirectDrawSurface7* sharedSurf = nullptr;
    EXPECT(dd7->CreateSurface(&sharedDesc, &sharedSurf, nullptr) == kDD_OK);
    if (!sharedSurf) {
        dd7->Release();
        return;
    }

    std::atomic<bool> stopReaders{false};
    std::atomic<int> mtErrors{0};
    std::atomic<int> enumPasses{0};
    std::atomic<int> sharedReads{0};

    // Background loader threads (4 workers modeling CDXAStateApp::LoadThread).
    constexpr int kLoaderThreads = 4;
    constexpr int kIterationsPerWorker = 40;
    std::vector<std::thread> loaders;
    loaders.reserve(kLoaderThreads);

    for (int t = 0; t < kLoaderThreads; ++t) {
        loaders.emplace_back([dd7, sharedSurf, t, &mtErrors]() {
            const PixelFormat fmts[4] = {
                PixelFormat::R5G6B5,
                PixelFormat::A1R5G5B5,
                PixelFormat::A4R4G4B4,
                PixelFormat::A8R8G8B8,
            };

            for (int i = 0; i < kIterationsPerWorker; ++i) {
                const PixelFormat fmt = fmts[(t + i) & 3];

                // Create a mipmapped texture chain (32x32 -> 1x1).
                DDSURFACEDESC2 td{};
                td.dwSize = sizeof(td);
                td.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                td.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_MIPMAP | kDDSCAPS_COMPLEX;
                td.ddsCaps.dwCaps2 = kDDSCAPS2_TEXTUREMANAGE;
                td.dwWidth = 32;
                td.dwHeight = 32;
                td.ddpfPixelFormat = MakePixelFormat(fmt);

                IDirectDrawSurface7* mip0 = nullptr;
                if (dd7->CreateSurface(&td, &mip0, nullptr) != kDD_OK || !mip0) {
                    mtErrors.fetch_add(1);
                    continue;
                }

                // Walk mip chain and fill every level via Lock/Unlock.
                IDirectDrawSurface7* cur = mip0;
                cur->AddRef();
                DDSCAPS2 mipCaps{};
                mipCaps.dwCaps = 0x00401000u;
                while (cur) {
                    DDSURFACEDESC2 ld{};
                    ld.dwSize = sizeof(ld);
                    if (cur->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) != kDD_OK) {
                        mtErrors.fetch_add(1);
                    } else {
                        std::memset(ld.lpSurface, static_cast<int>((t * 37 + i) & 0xFF), static_cast<size_t>(ld.lPitch) * ld.dwHeight);
                        if (cur->Unlock(nullptr) != kDD_OK) {
                            mtErrors.fetch_add(1);
                        }
                    }

                    IDirectDrawSurface7* next = nullptr;
                    const HRESULT hr = cur->GetAttachedSurface(&mipCaps, &next);
                    cur->Release();
                    cur = (hr == kDD_OK) ? next : nullptr;
                }

                // Set colorkey on root texture.
                DDCOLORKEY ck{0u, 0u};
                if (mip0->SetColorKey(kDDCKEY_SRCBLT, &ck) != kDD_OK) {
                    mtErrors.fetch_add(1);
                }

                // Create an offscreen target, format-convert Blt from mip0, attach/detach a Z-buffer.
                DDSURFACEDESC2 dstDesc{};
                dstDesc.dwSize = sizeof(dstDesc);
                dstDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                dstDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN;
                dstDesc.dwWidth = 16;
                dstDesc.dwHeight = 16;
                dstDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::X8R8G8B8);

                IDirectDrawSurface7* dst = nullptr;
                if (dd7->CreateSurface(&dstDesc, &dst, nullptr) == kDD_OK && dst) {
                    if (dst->Blt(nullptr, mip0, nullptr, kDDBLT_WAIT | kDDBLT_KEYSRC, nullptr) != kDD_OK) {
                        mtErrors.fetch_add(1);
                    }

                    DDSURFACEDESC2 zd{};
                    zd.dwSize = sizeof(zd);
                    zd.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                    zd.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER;
                    zd.dwWidth = 16;
                    zd.dwHeight = 16;
                    zd.ddpfPixelFormat = MakePixelFormat(PixelFormat::Z16);

                    IDirectDrawSurface7* z = nullptr;
                    if (dd7->CreateSurface(&zd, &z, nullptr) == kDD_OK && z) {
                        if (dst->AddAttachedSurface(z) != kDD_OK ||
                            dst->DeleteAttachedSurface(0, z) != kDD_OK) {
                            mtErrors.fetch_add(1);
                        }
                        z->Release();
                    }
                    dst->Release();
                } else {
                    mtErrors.fetch_add(1);
                }

                // Concurrently update the shared surface with a uniform color tag under Lock(WAIT).
                if (t == 0) {
                    DDSURFACEDESC2 sld{};
                    sld.dwSize = sizeof(sld);
                    if (sharedSurf->Lock(nullptr, &sld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK) {
                        const uint32_t tagColor = 0xFF000000u |
                            (static_cast<uint32_t>((i * 5 + 10) & 0xFF) << 16) |
                            (static_cast<uint32_t>((i * 7 + 20) & 0xFF) << 8) |
                            static_cast<uint32_t>((i * 11 + 30) & 0xFF);
                        for (DWORD y = 0; y < sld.dwHeight; ++y) {
                            auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(sld.lpSurface) + y * sld.lPitch);
                            for (DWORD x = 0; x < sld.dwWidth; ++x) {
                                row[x] = tagColor;
                            }
                        }
                        if (sharedSurf->Unlock(nullptr) != kDD_OK) {
                            mtErrors.fetch_add(1);
                        }
                    } else {
                        mtErrors.fetch_add(1);
                    }
                }

                mip0->Release();
            }
        });
    }

    // Concurrent reader/render thread enumerating live surfaces and snapshotting RGBA8 textures.
    std::thread reader([dd7, sharedSurf, &stopReaders, &mtErrors, &enumPasses, &sharedReads]() {
        Dx7Surface* sharedImpl = Dx7Surface::FromInterface(sharedSurf);
        std::vector<uint8_t> rgba;
        while (!stopReaders.load(std::memory_order_acquire)) {
            struct ReaderCtx {
                std::vector<uint8_t>* rgbaBuf;
                std::atomic<int>* errors;
            } rctx{&rgba, &mtErrors};

            auto cb = [](IDirectDrawSurface7* s, DDSURFACEDESC2*, LPVOID raw) -> HRESULT {
                auto* c = static_cast<ReaderCtx*>(raw);
                Dx7Surface* impl = Dx7Surface::FromInterface(s);
                if (impl && !IsDepthFormat(impl->GetPixelFormatEnum())) {
                    uint32_t w = 0, h = 0;
                    uint64_t gen = 0;
                    if (!impl->CopyPixelsAsRgba8(*c->rgbaBuf, w, h, gen) || w == 0 || h == 0) {
                        c->errors->fetch_add(1);
                    }
                }
                s->Release();
                return static_cast<HRESULT>(kDDENUMRET_OK);
            };

            if (dd7->EnumSurfaces(kDDENUMSURFACES_DOESEXIST | kDDENUMSURFACES_ALL, nullptr, &rctx, cb) != kDD_OK) {
                mtErrors.fetch_add(1);
            }
            enumPasses.fetch_add(1);

            // Verify no torn pixels on sharedSurf during concurrent Lock/Unlock writes.
            uint32_t sw = 0, sh = 0;
            uint64_t sgen = 0;
            if (sharedImpl->CopyPixelsAsRgba8(rgba, sw, sh, sgen) && sw == 32u && sh == 32u) {
                const uint8_t r0 = rgba[0], g0 = rgba[1], b0 = rgba[2], a0 = rgba[3];
                for (size_t px = 4; px < rgba.size(); px += 4) {
                    if (rgba[px] != r0 || rgba[px + 1] != g0 || rgba[px + 2] != b0 || rgba[px + 3] != a0) {
                        mtErrors.fetch_add(1);
                        break;
                    }
                }
                sharedReads.fetch_add(1);
            } else {
                mtErrors.fetch_add(1);
            }
        }
    });

    for (auto& th : loaders) {
        th.join();
    }
    stopReaders.store(true, std::memory_order_release);
    reader.join();

    EXPECT(mtErrors.load() == 0);
    EXPECT(enumPasses.load() >= 1);
    EXPECT(sharedReads.load() >= 1);

    sharedSurf->Release();
    dd7->Release();

    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
}

// ---------------------------------------------------------------------------
// Headless Hidden Window Helper (zero visible windows during check_bw.cmd)
// ---------------------------------------------------------------------------

struct HiddenTestWindow {
    HWND hwnd = nullptr;
    ATOM atom = 0;

    bool Create(int clientW, int clientH) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"SoaBwDx7HiddenTestWindowClass";
        atom = RegisterClassW(&wc);

        RECT rc{0, 0, clientW, clientH};
        AdjustWindowRectEx(&rc, WS_POPUP, FALSE, 0);
        hwnd = CreateWindowExW(
            0,
            wc.lpszClassName,
            L"BW DX7 Hidden Test",
            WS_POPUP, // Deliberately no WS_VISIBLE and never ShowWindow.
            64,
            48,
            rc.right - rc.left,
            rc.bottom - rc.top,
            nullptr,
            nullptr,
            wc.hInstance,
            nullptr
        );
        return hwnd != nullptr && IsWindow(hwnd) != FALSE && IsWindowVisible(hwnd) == FALSE;
    }

    bool ResizeClient(int clientW, int clientH) {
        if (!hwnd) return false;
        RECT rc{0, 0, clientW, clientH};
        AdjustWindowRectEx(&rc, WS_POPUP, FALSE, 0);
        return SetWindowPos(
            hwnd,
            nullptr,
            0,
            0,
            rc.right - rc.left,
            rc.bottom - rc.top,
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE
        ) != FALSE;
    }

    ~HiddenTestWindow() {
        if (hwnd) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        if (atom != 0) {
            UnregisterClassW(reinterpret_cast<LPCWSTR>(static_cast<uintptr_t>(atom)), GetModuleHandleW(nullptr));
            atom = 0;
        }
    }
};

bool PixelNear(const uint8_t* px, uint8_t r, uint8_t g, uint8_t b, uint8_t a, int tol = 4) {
    return std::abs(static_cast<int>(px[0]) - static_cast<int>(r)) <= tol &&
           std::abs(static_cast<int>(px[1]) - static_cast<int>(g)) <= tol &&
           std::abs(static_cast<int>(px[2]) - static_cast<int>(b)) <= tol &&
           std::abs(static_cast<int>(px[3]) - static_cast<int>(a)) <= tol;
}

// ---------------------------------------------------------------------------
// Headless D3D11 WARP Tests: Init, DebugLayer Fallback, Shaders & Teardown
// ---------------------------------------------------------------------------

void TestD3D11WarpInitShadersAndTeardown() {
    using namespace bw::dx7;

    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    const auto tempDir = MakeUniqueTempDir(L"d3d11_init");
    const auto logPath = tempDir / L"d3d11_init.log";
    bw::Logger::Init(logPath.wstring());

    D3D11Backend backend;
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.debugLayer = true; // Must fall back gracefully if Graphics Tools are not installed.
    opts.overrideVSync = true;
    opts.vsyncValue = false;

    EXPECT(backend.Initialize(opts));
    EXPECT(backend.IsInitialized());
    EXPECT(!backend.IsDeviceLost());
    EXPECT(backend.GetDriverType() == D3D_DRIVER_TYPE_WARP);
    EXPECT(backend.GetFeatureLevel() >= D3D_FEATURE_LEVEL_10_0);
    EXPECT(backend.ArePresentShadersReady());
    EXPECT(!backend.GetAdapterName().empty());
    EXPECT(!ContainsEmDash(backend.GetAdapterName()));

    backend.Shutdown();
    EXPECT(!backend.IsInitialized());
    EXPECT(backend.GetLastShutdownDeviceRefCount() == 0u);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);

    bw::Logger::Shutdown();
    const std::string logContent = ReadTextFile(logPath);
    EXPECT(logContent.find("D3D11 backend ready:") != std::string::npos);
    EXPECT(logContent.find("driver=WARP") != std::string::npos);
    EXPECT(!ContainsEmDash(logContent));

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

// ---------------------------------------------------------------------------
// Headless D3D11 WARP Tests: Lazy Mipmap/ColorKey Upload, RTV/DSV & Offscreen Present
// ---------------------------------------------------------------------------

void TestD3D11WarpLazyMipmapColorKeyRtvDsvUpload() {
    using namespace bw::dx7;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.debugLayer = false;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);

    // 1. Create a 16x16 R5G6B5 mipmap chain (5 levels: 16, 8, 4, 2, 1) like soa.exe 0x624D40.
    DDSURFACEDESC2 texDesc{};
    texDesc.dwSize = sizeof(texDesc);
    texDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    texDesc.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_MIPMAP | kDDSCAPS_COMPLEX;
    texDesc.ddsCaps.dwCaps2 = kDDSCAPS2_TEXTUREMANAGE;
    texDesc.dwWidth = 16;
    texDesc.dwHeight = 16;
    texDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::R5G6B5);

    IDirectDrawSurface7* mip0 = nullptr;
    EXPECT(dd7->CreateSurface(&texDesc, &mip0, nullptr) == kDD_OK);
    EXPECT(mip0 != nullptr);
    if (!mip0) {
        dd7->Release();
        return;
    }

    Dx7Surface* mip0Impl = Dx7Surface::FromInterface(mip0);
    EXPECT(!mip0Impl->HasGpuResources()); // Lazy: zero GPU objects before render-thread sync.

    // Populate all 5 mip levels: pixel (0,0) = magenta key (0xF81F), rest = level-unique color.
    const uint16_t kMagenta565 = 0xF81Fu;
    const uint16_t levelColors[5] = {
        0xF800u, // mip 0: red
        0x07E0u, // mip 1: green
        0x001Fu, // mip 2: blue
        0xFFE0u, // mip 3: yellow
        0xFFFFu, // mip 4: white
    };

    Dx7Surface* mip2Impl = nullptr;
    {
        IDirectDrawSurface7* cur = mip0;
        cur->AddRef();
        DDSCAPS2 mipCaps{};
        mipCaps.dwCaps = 0x00401000u;
        for (int lvl = 0; lvl < 5 && cur != nullptr; ++lvl) {
            if (lvl == 2) mip2Impl = Dx7Surface::FromInterface(cur);
            DDSURFACEDESC2 ld{};
            ld.dwSize = sizeof(ld);
            EXPECT(cur->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
            for (DWORD y = 0; y < ld.dwHeight; ++y) {
                auto* row = reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
                for (DWORD x = 0; x < ld.dwWidth; ++x) {
                    row[x] = (x == 0 && y == 0 && lvl < 4) ? kMagenta565 : levelColors[lvl];
                }
            }
            EXPECT(cur->Unlock(nullptr) == kDD_OK);

            IDirectDrawSurface7* next = nullptr;
            const HRESULT hr = cur->GetAttachedSurface(&mipCaps, &next);
            cur->Release();
            cur = (hr == kDD_OK) ? next : nullptr;
        }
    }
    EXPECT(mip2Impl != nullptr);

    // Set DDCKEY_SRCBLT on root mip0 ONLY (sublevels inherit it).
    DDCOLORKEY ck{kMagenta565, kMagenta565};
    EXPECT(mip0->SetColorKey(kDDCKEY_SRCBLT, &ck) == kDD_OK);
    EXPECT(!mip0Impl->HasGpuResources()); // Still lazy!

    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
    EXPECT(backend != nullptr && backend->IsInitialized());
    if (!backend) {
        mip0->Release();
        dd7->Release();
        return;
    }

    // First sync allocates 5-mip ID3D11Texture2D + SRV and uploads all 5 levels.
    ID3D11ShaderResourceView* srv = backend->SyncSurfaceTexture(mip0Impl);
    EXPECT(srv != nullptr);
    EXPECT(mip0Impl->HasGpuResources());
    EXPECT(backend->GetStats().textureAllocations == 1u);
    EXPECT(backend->GetStats().mipUploads == 5u);

    // Verify mip 0, mip 1, and mip 2 on GPU via staging readback (including inherited colorkey alpha).
    std::vector<uint8_t> rb;
    uint32_t rw = 0, rh = 0;
    EXPECT(backend->ReadbackTexture2D(mip0Impl->GetGpuTexture(), 0u, rb, rw, rh));
    EXPECT(rw == 16u && rh == 16u);
    EXPECT(rb[3] == 0u); // mip0 (0,0) magenta -> alpha 0
    EXPECT(PixelNear(&rb[(1 * rw + 1) * 4], 255, 0, 0, 255)); // mip0 (1,1) red, alpha 255

    EXPECT(backend->ReadbackTexture2D(mip0Impl->GetGpuTexture(), 1u, rb, rw, rh));
    EXPECT(rw == 8u && rh == 8u);
    EXPECT(rb[3] == 0u); // mip1 (0,0) inherited root colorkey -> alpha 0
    EXPECT(PixelNear(&rb[(1 * rw + 1) * 4], 0, 255, 0, 255)); // mip1 (1,1) green, alpha 255

    EXPECT(backend->ReadbackTexture2D(mip0Impl->GetGpuTexture(), 2u, rb, rw, rh));
    EXPECT(rw == 4u && rh == 4u);
    EXPECT(rb[3] == 0u); // mip2 (0,0) inherited root colorkey -> alpha 0
    EXPECT(PixelNear(&rb[(1 * rw + 1) * 4], 0, 0, 255, 255)); // mip2 (1,1) blue, alpha 255

    // Second sync with zero edits performs zero subresource uploads.
    EXPECT(backend->SyncSurfaceTexture(mip0Impl) == srv);
    EXPECT(backend->GetStats().mipUploads == 5u);

    // Dirty only mip 2 (change non-key pixels to cyan 0x07FF) -> exactly 1 mip re-uploads.
    {
        DDSURFACEDESC2 ld{};
        ld.dwSize = sizeof(ld);
        EXPECT(mip2Impl->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
        for (DWORD y = 0; y < ld.dwHeight; ++y) {
            auto* row = reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
            for (DWORD x = 0; x < ld.dwWidth; ++x) {
                row[x] = (x == 0 && y == 0) ? kMagenta565 : 0x07FFu;
            }
        }
        EXPECT(mip2Impl->Unlock(nullptr) == kDD_OK);
    }
    EXPECT(backend->SyncSurfaceTexture(mip0Impl) == srv);
    EXPECT(backend->GetStats().mipUploads == 6u);
    EXPECT(backend->ReadbackTexture2D(mip0Impl->GetGpuTexture(), 2u, rb, rw, rh));
    EXPECT(rb[3] == 0u);
    EXPECT(PixelNear(&rb[(1 * rw + 1) * 4], 0, 255, 255, 255));

    // Clearing root colorkey re-uploads inheriting levels so magenta becomes opaque (alpha 255),
    // while a sublevel with its own explicit DDCKEY_SRCBLT override keeps its own alpha key.
    Dx7Surface* mip1Impl = mip0Impl->GetNextMipLevel();
    EXPECT(mip1Impl != nullptr);
    if (mip1Impl) {
        DDCOLORKEY subCk{0x07E0u, 0x07E0u}; // green key on mip 1 only
        EXPECT(mip1Impl->SetColorKey(kDDCKEY_SRCBLT, &subCk) == kDD_OK);
    }
    EXPECT(mip0->SetColorKey(kDDCKEY_SRCBLT, nullptr) == kDD_OK);
    EXPECT(backend->SyncSurfaceTexture(mip0Impl) == srv);
    EXPECT(backend->GetStats().mipUploads == 11u);
    EXPECT(backend->ReadbackTexture2D(mip0Impl->GetGpuTexture(), 2u, rb, rw, rh));
    EXPECT(PixelNear(&rb[0], 255, 0, 255, 255)); // mip 2 inherited cleared root colorkey -> opaque
    EXPECT(backend->ReadbackTexture2D(mip0Impl->GetGpuTexture(), 1u, rb, rw, rh));
    EXPECT(PixelNear(&rb[0], 255, 0, 255, 255)); // mip 1 (0,0) magenta is no longer keyed
    EXPECT(rb[(1 * rw + 1) * 4 + 3] == 0u);      // mip 1 (1,1) green matches mip 1's own colorkey -> alpha 0

    // 2. Test RTV allocation, DSV allocation, and offscreen RenderSurfaceToTarget shader pass.
    DDSURFACEDESC2 rttDesc{};
    rttDesc.dwSize = sizeof(rttDesc);
    rttDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    rttDesc.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY;
    rttDesc.dwWidth = 64;
    rttDesc.dwHeight = 64;
    rttDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);

    IDirectDrawSurface7* rttSurf = nullptr;
    EXPECT(dd7->CreateSurface(&rttDesc, &rttSurf, nullptr) == kDD_OK);
    EXPECT(rttSurf != nullptr);

    DDSURFACEDESC2 srcDesc = rttDesc;
    srcDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN;
    srcDesc.dwWidth = 32;
    srcDesc.dwHeight = 32;
    IDirectDrawSurface7* srcQuad = nullptr;
    EXPECT(dd7->CreateSurface(&srcDesc, &srcQuad, nullptr) == kDD_OK);
    EXPECT(srcQuad != nullptr);

    // Fill 32x32 srcQuad with 4 color quadrants (TL=Red, TR=Green, BL=Blue, BR=Yellow).
    if (srcQuad) {
        DDSURFACEDESC2 ld{};
        ld.dwSize = sizeof(ld);
        EXPECT(srcQuad->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
        for (DWORD y = 0; y < ld.dwHeight; ++y) {
            auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
            for (DWORD x = 0; x < ld.dwWidth; ++x) {
                if (y < 16 && x < 16) row[x] = 0x80FF0000u;      // Red (alpha 0x80 -> present outputs 0xFF)
                else if (y < 16 && x >= 16) row[x] = 0xFF00FF00u; // Green
                else if (y >= 16 && x < 16) row[x] = 0xFF0000FFu; // Blue
                else row[x] = 0xFFFFFF00u;                        // Yellow
            }
        }
        EXPECT(srcQuad->Unlock(nullptr) == kDD_OK);
    }

    if (rttSurf && srcQuad) {
        Dx7Surface* rttImpl = Dx7Surface::FromInterface(rttSurf);
        Dx7Surface* srcImpl = Dx7Surface::FromInterface(srcQuad);
        ID3D11RenderTargetView* rtv = backend->EnsureSurfaceRtv(rttImpl);
        EXPECT(rtv != nullptr);

        EXPECT(backend->RenderSurfaceToTarget(srcImpl, rtv, 64u, 64u, nullptr, nullptr));
        EXPECT(backend->ReadbackTexture2D(rttImpl->GetGpuTexture(), 0u, rb, rw, rh));
        EXPECT(rw == 64u && rh == 64u);
        EXPECT(PixelNear(&rb[(8 * rw + 8) * 4], 255, 0, 0, 255));     // TL Red, opaque alpha
        EXPECT(PixelNear(&rb[(8 * rw + 56) * 4], 0, 255, 0, 255));    // TR Green
        EXPECT(PixelNear(&rb[(56 * rw + 8) * 4], 0, 0, 255, 255));    // BL Blue
        EXPECT(PixelNear(&rb[(56 * rw + 56) * 4], 255, 255, 0, 255)); // BR Yellow
    }

    // Depth-stencil view (DSV) allocation for Z16 and Z32 surfaces.
    const PixelFormat zFormats[2] = {PixelFormat::Z16, PixelFormat::Z32};
    for (PixelFormat zf : zFormats) {
        DDSURFACEDESC2 zd{};
        zd.dwSize = sizeof(zd);
        zd.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        zd.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY;
        zd.dwWidth = 64;
        zd.dwHeight = 64;
        zd.ddpfPixelFormat = MakePixelFormat(zf);

        IDirectDrawSurface7* zSurf = nullptr;
        EXPECT(dd7->CreateSurface(&zd, &zSurf, nullptr) == kDD_OK);
        if (zSurf) {
            Dx7Surface* zImpl = Dx7Surface::FromInterface(zSurf);
            EXPECT(backend->SyncSurfaceTexture(zImpl) == nullptr);
            EXPECT(backend->EnsureSurfaceDsv(zImpl) != nullptr);
            zSurf->Release();
        }
    }

    if (srcQuad) srcQuad->Release();
    if (rttSurf) rttSurf->Release();
    mip0->Release();
    dd7->Release();

    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

// ---------------------------------------------------------------------------
// Headless D3D11 WARP Tests: Windowed Blt Present, Fullscreen Flip, Resize & Recovery
// ---------------------------------------------------------------------------

void TestD3D11WarpSwapChainPresentResizeAndRecovery() {
    using namespace bw::dx7;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    HiddenTestWindow win;
    EXPECT(win.Create(128, 96));
    if (!win.hwnd) return;

    // --- Part A: Windowed / Borderless Blt-to-primary (0x624CF2) + Resize ---
    {
        IDirectDraw7* dd7 = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
        if (!dd7) return;

        auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
        D3D11BackendOptions opts{};
        opts.forceWarp = true;
        opts.debugLayer = false;
        opts.overrideVSync = true;
        opts.vsyncValue = false;
        ddImpl->ConfigureD3D11Backend(opts);

        EXPECT(dd7->SetCooperativeLevel(win.hwnd, 0x0080u) == kDD_OK);
        EXPECT(dd7->SetCooperativeLevel(win.hwnd, 0x0808u) == kDD_OK); // DDSCL_NORMAL | DDSCL_FPUSETUP

        DDSURFACEDESC2 priDesc{};
        priDesc.dwSize = sizeof(priDesc);
        priDesc.dwFlags = kDDSD_CAPS;
        priDesc.ddsCaps.dwCaps = kDDSCAPS_PRIMARYSURFACE;
        IDirectDrawSurface7* primary = nullptr;
        EXPECT(dd7->CreateSurface(&priDesc, &primary, nullptr) == kDD_OK);

        IDirectDrawClipper* clipper = nullptr;
        EXPECT(dd7->CreateClipper(0, &clipper, nullptr) == kDD_OK);
        if (clipper && primary) {
            EXPECT(clipper->SetHWnd(0, win.hwnd) == kDD_OK);
            EXPECT(primary->SetClipper(clipper) == kDD_OK);
            clipper->Release();
        }

        DDSURFACEDESC2 bbDesc{};
        bbDesc.dwSize = sizeof(bbDesc);
        bbDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        bbDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE;
        bbDesc.dwWidth = 128;
        bbDesc.dwHeight = 96;
        bbDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::X8R8G8B8);
        IDirectDrawSurface7* backbuf = nullptr;
        EXPECT(dd7->CreateSurface(&bbDesc, &backbuf, nullptr) == kDD_OK);

        if (primary && backbuf) {
            DDSURFACEDESC2 ld{};
            ld.dwSize = sizeof(ld);
            EXPECT(backbuf->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
            for (DWORD y = 0; y < ld.dwHeight; ++y) {
                auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
                for (DWORD x = 0; x < ld.dwWidth; ++x) {
                    if (y < 48 && x < 64) row[x] = 0x00FF0000u;      // TL Red
                    else if (y < 48 && x >= 64) row[x] = 0x0000FF00u; // TR Green
                    else if (y >= 48 && x < 64) row[x] = 0x000000FFu; // BL Blue
                    else row[x] = 0x00FFFFFFu;                        // BR White
                }
            }
            EXPECT(backbuf->Unlock(nullptr) == kDD_OK);

            // Screen-space dest rect via ClientToScreen (exact soa.exe 0x624CF2 pattern).
            RECT clientRc{};
            EXPECT(GetClientRect(win.hwnd, &clientRc) != FALSE);
            POINT tl{clientRc.left, clientRc.top};
            POINT br{clientRc.right, clientRc.bottom};
            ClientToScreen(win.hwnd, &tl);
            ClientToScreen(win.hwnd, &br);
            RECT screenDst{tl.x, tl.y, br.x, br.y};
            RECT srcRc{0, 0, 128, 96};

            EXPECT(primary->Blt(&screenDst, backbuf, &srcRc, kDDBLT_WAIT | kDDBLT_DDFX, nullptr) == kDD_OK);

            D3D11Backend* backend = ddImpl->GetD3D11Backend();
            EXPECT(backend != nullptr && backend->GetSwapChain() != nullptr);
            if (backend) {
                EXPECT(backend->GetSwapChainWidth() == 128u);
                EXPECT(backend->GetSwapChainHeight() == 96u);
                EXPECT(backend->GetStats().presentCalls == 1u);

                std::vector<uint8_t> rb;
                uint32_t rw = 0, rh = 0;
                EXPECT(backend->ReadbackSwapChainBackBuffer(rb, rw, rh));
                EXPECT(rw == 128u && rh == 96u);
                EXPECT(PixelNear(&rb[(16 * rw + 16) * 4], 255, 0, 0, 255));
                EXPECT(PixelNear(&rb[(16 * rw + 112) * 4], 0, 255, 0, 255));
                EXPECT(PixelNear(&rb[(80 * rw + 16) * 4], 0, 0, 255, 255));
                EXPECT(PixelNear(&rb[(80 * rw + 112) * 4], 255, 255, 255, 255));

                // Clean swapchain resize when window client dimensions change.
                EXPECT(win.ResizeClient(160, 120));
                EXPECT(GetClientRect(win.hwnd, &clientRc) != FALSE);
                tl = POINT{clientRc.left, clientRc.top};
                br = POINT{clientRc.right, clientRc.bottom};
                ClientToScreen(win.hwnd, &tl);
                ClientToScreen(win.hwnd, &br);
                screenDst = RECT{tl.x, tl.y, br.x, br.y};

                EXPECT(primary->Blt(&screenDst, backbuf, &srcRc, kDDBLT_WAIT | kDDBLT_DDFX, nullptr) == kDD_OK);
                EXPECT(backend->GetSwapChainWidth() == 160u);
                EXPECT(backend->GetSwapChainHeight() == 120u);
                EXPECT(backend->GetStats().resizeCalls >= 1u);

                EXPECT(backend->ReadbackSwapChainBackBuffer(rb, rw, rh));
                EXPECT(rw == 160u && rh == 120u);
                EXPECT(PixelNear(&rb[(20 * rw + 20) * 4], 255, 0, 0, 255));
                EXPECT(PixelNear(&rb[(20 * rw + 140) * 4], 0, 255, 0, 255));
                EXPECT(PixelNear(&rb[(100 * rw + 20) * 4], 0, 0, 255, 255));
                EXPECT(PixelNear(&rb[(100 * rw + 140) * 4], 255, 255, 255, 255));
            }
        }

        if (backbuf) backbuf->Release();
        if (primary) primary->Release();
        dd7->Release();
    }

    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);

    // --- Part B: Fullscreen Flip (0x624CC8), Config-Driven VSync, Recovery & Zero-Leak Teardown ---
    {
        IDirectDraw7* dd7 = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
        if (!dd7) return;

        auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
        D3D11BackendOptions opts{};
        opts.forceWarp = true;
        opts.debugLayer = false;
        opts.overrideVSync = true;
        opts.vsyncValue = true; // Must override soa.exe's hardcoded DDFLIP_NOVSYNC.
        ddImpl->ConfigureD3D11Backend(opts);

        EXPECT(dd7->SetCooperativeLevel(win.hwnd, 0x0080u) == kDD_OK);
        EXPECT(dd7->SetCooperativeLevel(win.hwnd, 0x0D53u) == kDD_OK); // Exclusive fullscreen
        EXPECT(dd7->SetDisplayMode(320, 240, 32, 60, 0) == kDD_OK);

        DDSURFACEDESC2 priDesc{};
        priDesc.dwSize = sizeof(priDesc);
        priDesc.dwFlags = kDDSD_CAPS | kDDSD_BACKBUFFERCOUNT;
        priDesc.ddsCaps.dwCaps = kDDSCAPS_PRIMARYSURFACE | kDDSCAPS_FLIP | kDDSCAPS_COMPLEX | kDDSCAPS_3DDEVICE;
        priDesc.dwBackBufferCount = 1;
        IDirectDrawSurface7* primary = nullptr;
        EXPECT(dd7->CreateSurface(&priDesc, &primary, nullptr) == kDD_OK);

        IDirectDrawSurface7* backbuf = nullptr;
        if (primary) {
            DDSCAPS2 bbCaps{};
            bbCaps.dwCaps = kDDSCAPS_BACKBUFFER;
            EXPECT(primary->GetAttachedSurface(&bbCaps, &backbuf) == kDD_OK);
        }

        if (primary && backbuf) {
            auto fillSolid32 = [](IDirectDrawSurface7* surf, uint32_t xrgb) {
                DDSURFACEDESC2 ld{};
                ld.dwSize = sizeof(ld);
                if (surf->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) != kDD_OK) return false;
                for (DWORD y = 0; y < ld.dwHeight; ++y) {
                    auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
                    for (DWORD x = 0; x < ld.dwWidth; ++x) {
                        row[x] = xrgb;
                    }
                }
                return surf->Unlock(nullptr) == kDD_OK;
            };

            // Flip with DDFLIP_WAIT | DDFLIP_NOVSYNC (exact soa.exe 0x624CC8 call); verify VSync=1 honored.
            EXPECT(fillSolid32(backbuf, 0x0000DCFFu)); // Cyan (R=0, G=220, B=255)
            EXPECT(primary->Flip(nullptr, kDDFLIP_WAIT | kDDFLIP_NOVSYNC) == kDD_OK);

            D3D11Backend* backend = ddImpl->GetD3D11Backend();
            EXPECT(backend != nullptr && backend->GetSwapChain() != nullptr);
            if (backend) {
                EXPECT(backend->GetSwapChainWidth() == 320u);
                EXPECT(backend->GetSwapChainHeight() == 240u);
                EXPECT(backend->GetLastPresentSyncInterval() == 1u);

                std::vector<uint8_t> rb;
                uint32_t rw = 0, rh = 0;
                EXPECT(backend->ReadbackSwapChainBackBuffer(rb, rw, rh));
                EXPECT(rw == 320u && rh == 240u);
                EXPECT(PixelNear(&rb[(120 * rw + 160) * 4], 0, 220, 255, 255));

                // Toggle VSync override to 0 and flip magenta.
                opts.vsyncValue = false;
                ddImpl->ConfigureD3D11Backend(opts);
                EXPECT(fillSolid32(backbuf, 0x00FF14B4u)); // Magenta (R=255, G=20, B=180)
                EXPECT(primary->Flip(nullptr, kDDFLIP_WAIT | kDDFLIP_NOVSYNC) == kDD_OK);
                EXPECT(backend->GetLastPresentSyncInterval() == 0u);

                EXPECT(backend->ReadbackSwapChainBackBuffer(rb, rw, rh));
                EXPECT(PixelNear(&rb[(120 * rw + 160) * 4], 255, 20, 180, 255));

                // TestCooperativeLevel / FlipToGDISurface / RestoreAllSurfaces device-loss recovery.
                EXPECT(dd7->TestCooperativeLevel() == kDD_OK);
                EXPECT(dd7->FlipToGDISurface() == kDD_OK);

                Dx7Surface* primaryImpl = Dx7Surface::FromInterface(primary);
                EXPECT(primaryImpl->HasGpuResources());

                backend->SimulateDeviceLostForTest();
                EXPECT(dd7->TestCooperativeLevel() == kDDERR_SURFACELOST);
                EXPECT(primary->Flip(nullptr, kDDFLIP_WAIT) == kDDERR_SURFACELOST);

                EXPECT(dd7->RestoreAllSurfaces() == kDD_OK);
                EXPECT(dd7->TestCooperativeLevel() == kDD_OK);
                EXPECT(!primaryImpl->HasGpuResources()); // GPU cache invalidated cleanly.

                // Flip back to the cyan frame (stored intact in backbuf CPU pixels) without rewriting it.
                EXPECT(primary->Flip(nullptr, kDDFLIP_WAIT) == kDD_OK);
                D3D11Backend* recoveredBackend = ddImpl->GetD3D11Backend();
                EXPECT(recoveredBackend != nullptr && recoveredBackend->IsInitialized());
                if (recoveredBackend) {
                    EXPECT(recoveredBackend->ReadbackSwapChainBackBuffer(rb, rw, rh));
                    EXPECT(PixelNear(&rb[(120 * rw + 160) * 4], 0, 220, 255, 255));
                }
            }
        }

        if (backbuf) backbuf->Release();
        if (primary) primary->Release();
        dd7->Release();
    }

    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

// ---------------------------------------------------------------------------
// Headless D3D11 WARP Test: Background LoadThread + Render-Thread Lazy GPU Sync
// ---------------------------------------------------------------------------

void TestD3D11WarpConcurrentLoadThreadSafeSync() {
    using namespace bw::dx7;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.debugLayer = false;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);

    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
    EXPECT(backend != nullptr);
    if (!backend) {
        dd7->Release();
        return;
    }

    std::mutex queueMutex;
    std::vector<IDirectDrawSurface7*> readyQueue;
    std::atomic<bool> loaderDone{false};
    std::atomic<int> loaderErrors{0};

    // Background thread creates mipmapped textures, populates them, sets colorkey, and hands off.
    // Never touches ID3D11DeviceContext.
    std::thread loader([dd7, &queueMutex, &readyQueue, &loaderDone, &loaderErrors]() {
        for (int i = 0; i < 24; ++i) {
            DDSURFACEDESC2 td{};
            td.dwSize = sizeof(td);
            td.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
            td.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_MIPMAP | kDDSCAPS_COMPLEX;
            td.dwWidth = 16;
            td.dwHeight = 16;
            td.ddpfPixelFormat = MakePixelFormat((i & 1) ? PixelFormat::R5G6B5 : PixelFormat::A4R4G4B4);

            IDirectDrawSurface7* surf = nullptr;
            if (dd7->CreateSurface(&td, &surf, nullptr) != kDD_OK || !surf) {
                loaderErrors.fetch_add(1);
                continue;
            }

            DDSURFACEDESC2 ld{};
            ld.dwSize = sizeof(ld);
            if (surf->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK) {
                std::memset(ld.lpSurface, static_cast<int>(0x40 + i), static_cast<size_t>(ld.lPitch) * ld.dwHeight);
                if (surf->Unlock(nullptr) != kDD_OK) {
                    loaderErrors.fetch_add(1);
                }
            } else {
                loaderErrors.fetch_add(1);
            }

            DDCOLORKEY ck{0u, 0u};
            if (surf->SetColorKey(kDDCKEY_SRCBLT, &ck) != kDD_OK) {
                loaderErrors.fetch_add(1);
            }

            {
                std::lock_guard<std::mutex> lock(queueMutex);
                readyQueue.push_back(surf);
            }
        }
        loaderDone.store(true, std::memory_order_release);
    });

    // Render thread drains queue, lazily uploads on D3D11 WARP, and releases surfaces.
    int syncedCount = 0;
    while (true) {
        std::vector<IDirectDrawSurface7*> batch;
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            batch.swap(readyQueue);
        }
        for (IDirectDrawSurface7* surf : batch) {
            Dx7Surface* impl = Dx7Surface::FromInterface(surf);
            EXPECT(backend->SyncSurfaceTexture(impl) != nullptr);
            ++syncedCount;
            surf->Release();
        }
        if (loaderDone.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lock(queueMutex);
            if (readyQueue.empty()) break;
        } else if (batch.empty()) {
            std::this_thread::yield();
        }
    }

    loader.join();
    EXPECT(loaderErrors.load() == 0);
    EXPECT(syncedCount == 24);

    dd7->Release();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

// ---------------------------------------------------------------------------
// D3D7 ABI Constants & Slice 1 Follow-up Verification (f2/f3/f7/f8)
// ---------------------------------------------------------------------------

void TestD3D7ConstantsAndFollowups() {
    using namespace bw::dx7;

    // Spot-check exact DirectX 7 ABI constant values used by soa.exe.
    EXPECT(kDDBLT_ASYNC == 0x00000200u);
    EXPECT(kD3DRENDERSTATE_TEXTUREPERSPECTIVE == 4u);
    EXPECT(kD3DRENDERSTATE_ZENABLE == 7u);
    EXPECT(kD3DRENDERSTATE_FILLMODE == 8u);
    EXPECT(kD3DRENDERSTATE_SHADEMODE == 9u);
    EXPECT(kD3DRENDERSTATE_ZWRITEENABLE == 14u);
    EXPECT(kD3DRENDERSTATE_ALPHATESTENABLE == 15u);
    EXPECT(kD3DRENDERSTATE_SRCBLEND == 19u);
    EXPECT(kD3DRENDERSTATE_DESTBLEND == 20u);
    EXPECT(kD3DRENDERSTATE_CULLMODE == 22u);
    EXPECT(kD3DRENDERSTATE_ZFUNC == 23u);
    EXPECT(kD3DRENDERSTATE_ALPHAREF == 24u);
    EXPECT(kD3DRENDERSTATE_ALPHAFUNC == 25u);
    EXPECT(kD3DRENDERSTATE_DITHERENABLE == 26u);
    EXPECT(kD3DRENDERSTATE_ALPHABLENDENABLE == 27u);
    EXPECT(kD3DRENDERSTATE_FOGENABLE == 28u);
    EXPECT(kD3DRENDERSTATE_SPECULARENABLE == 29u);
    EXPECT(kD3DRENDERSTATE_FOGCOLOR == 34u);
    EXPECT(kD3DRENDERSTATE_FOGTABLEMODE == 35u);
    EXPECT(kD3DRENDERSTATE_FOGSTART == 36u);
    EXPECT(kD3DRENDERSTATE_FOGEND == 37u);
    EXPECT(kD3DRENDERSTATE_FOGDENSITY == 38u);
    EXPECT(kD3DRENDERSTATE_CLIPPING == 136u);
    EXPECT(kD3DRENDERSTATE_LIGHTING == 137u);
    EXPECT(kD3DRENDERSTATE_AMBIENT == 139u);
    EXPECT(kD3DRENDERSTATE_FOGVERTEXMODE == 140u);
    EXPECT(kD3DRENDERSTATE_NORMALIZENORMALS == 143u);

    EXPECT(kD3DTSS_COLOROP == 1u && kD3DTSS_COLORARG1 == 2u && kD3DTSS_COLORARG2 == 3u);
    EXPECT(kD3DTSS_ALPHAOP == 4u && kD3DTSS_ALPHAARG1 == 5u && kD3DTSS_ALPHAARG2 == 6u);
    EXPECT(kD3DTSS_TEXCOORDINDEX == 11u && kD3DTSS_ADDRESS == 12u);
    EXPECT(kD3DTSS_ADDRESSU == 13u && kD3DTSS_ADDRESSV == 14u);
    EXPECT(kD3DTSS_MAGFILTER == 16u && kD3DTSS_MINFILTER == 17u && kD3DTSS_MIPFILTER == 18u);

    EXPECT(kD3DTRANSFORMSTATE_WORLD == 1u && kD3DTRANSFORMSTATE_VIEW == 2u && kD3DTRANSFORMSTATE_PROJECTION == 3u);
    EXPECT((kD3DFVF_XYZ | kD3DFVF_NORMAL | kD3DFVF_DIFFUSE | kD3DFVF_TEX2) == 0x252u);
    EXPECT((kD3DFVF_XYZRHW | kD3DFVF_DIFFUSE | kD3DFVF_SPECULAR | kD3DFVF_TEX2) == 0x2C4u);
    EXPECT((kD3DVOP_TRANSFORM | kD3DVOP_LIGHT) == 0x401u);
    EXPECT((kD3DVOP_TRANSFORM | kD3DVOP_LIGHT | kD3DVOP_CLIP) == 0x405u);
    EXPECT(kD3DPT_TRIANGLELIST == 4u && kD3DTOP_MODULATE2X == 5u && kD3DTA_TEXTURE == 2u);
    EXPECT(kD3DBLEND_SRCALPHA == 5u && kD3DCMP_LESSEQUAL == 4u && kD3DTEXF_LINEAR == 2u);
    EXPECT(kD3DTADDRESS_WRAP == 1u && kD3DLIGHT_DIRECTIONAL == 3u && kD3DSBT_ALL == 1u);
    EXPECT(kD3DVBCAPS_WRITEONLY == 0x00010000u && kD3DVBCAPS_SYSTEMMEMORY == 0x00000800u);

    // Follow-up f8: Restore() and RestoreAllSurfaces() clear surfaceLost_ across implicit children
    // (implicit backbuffers and mipmap sublevels), not just the root surface.
    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();
    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;
    EXPECT(dd7->SetDisplayMode(640, 480, 32, 60, 0) == kDD_OK);

    DDSURFACEDESC2 pd{};
    pd.dwSize = sizeof(pd);
    pd.dwFlags = kDDSD_CAPS | kDDSD_BACKBUFFERCOUNT;
    pd.ddsCaps.dwCaps = kDDSCAPS_PRIMARYSURFACE | kDDSCAPS_FLIP | kDDSCAPS_COMPLEX | kDDSCAPS_3DDEVICE;
    pd.dwBackBufferCount = 1;
    IDirectDrawSurface7* primary = nullptr;
    EXPECT(dd7->CreateSurface(&pd, &primary, nullptr) == kDD_OK);

    IDirectDrawSurface7* back = nullptr;
    if (primary) {
        DDSCAPS2 bbCaps{};
        bbCaps.dwCaps = kDDSCAPS_BACKBUFFER;
        EXPECT(primary->GetAttachedSurface(&bbCaps, &back) == kDD_OK);
    }

    DDSURFACEDESC2 md{};
    md.dwSize = sizeof(md);
    md.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    md.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_MIPMAP | kDDSCAPS_COMPLEX;
    md.dwWidth = 16;
    md.dwHeight = 16;
    md.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mip0 = nullptr;
    EXPECT(dd7->CreateSurface(&md, &mip0, nullptr) == kDD_OK);

    if (primary && back && mip0) {
        Dx7Surface* priImpl = Dx7Surface::FromInterface(primary);
        Dx7Surface* backImpl = Dx7Surface::FromInterface(back);
        Dx7Surface* mip0Impl = Dx7Surface::FromInterface(mip0);
        Dx7Surface* mip1Impl = mip0Impl ? mip0Impl->GetNextMipLevel() : nullptr;
        EXPECT(mip1Impl != nullptr);

        priImpl->SetLost(true);
        backImpl->SetLost(true);
        mip0Impl->SetLost(true);
        if (mip1Impl) mip1Impl->SetLost(true);

        EXPECT(primary->IsLost() == kDDERR_SURFACELOST);
        EXPECT(back->IsLost() == kDDERR_SURFACELOST);
        EXPECT(mip0->IsLost() == kDDERR_SURFACELOST);
        if (mip1Impl) EXPECT(mip1Impl->IsLost() == kDDERR_SURFACELOST);

        EXPECT(dd7->RestoreAllSurfaces() == kDD_OK);

        EXPECT(primary->IsLost() == kDD_OK);
        EXPECT(back->IsLost() == kDD_OK);
        EXPECT(mip0->IsLost() == kDD_OK);
        if (mip1Impl) EXPECT(mip1Impl->IsLost() == kDD_OK);
    }

    if (mip0) mip0->Release();
    if (back) back->Release();
    if (primary) primary->Release();
    dd7->Release();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
}

// ---------------------------------------------------------------------------
// IDirect3D7: QI Identity, EnumDevices, EnumZBufferFormats, EvictManagedTextures
// ---------------------------------------------------------------------------

void TestDirect3D7Core() {
    using namespace bw::dx7;

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    // 1. Shared COM identity and refcount across IDirectDraw7, IDirectDraw, IDirectDraw2, and IDirect3D7.
    IDirect3D7* d3d = nullptr;
    IDirectDraw* dd1 = nullptr;
    IDirectDraw2* dd2 = nullptr;
    EXPECT(dd7->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);
    EXPECT(d3d != nullptr);
    EXPECT(dd7->QueryInterface(kIID_IDirectDraw, reinterpret_cast<void**>(&dd1)) == kDD_OK);
    EXPECT(dd7->QueryInterface(kIID_IDirectDraw2, reinterpret_cast<void**>(&dd2)) == kDD_OK);

    if (d3d && dd1 && dd2) {
        // Legacy interfaces also QI to the exact same IDirect3D7.
        IDirect3D7* d3dFrom1 = nullptr;
        IDirect3D7* d3dFrom2 = nullptr;
        EXPECT(dd1->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3dFrom1)) == kDD_OK);
        EXPECT(dd2->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3dFrom2)) == kDD_OK);
        EXPECT(d3dFrom1 == d3d && d3dFrom2 == d3d);
        if (d3dFrom1) d3dFrom1->Release();
        if (d3dFrom2) d3dFrom2->Release();

        // Canonical IUnknown identity matches across all 4 interfaces.
        IUnknown* uDd7 = nullptr;
        IUnknown* uDd1 = nullptr;
        IUnknown* uDd2 = nullptr;
        IUnknown* uD3d = nullptr;
        EXPECT(dd7->QueryInterface(kIID_IUnknown, reinterpret_cast<void**>(&uDd7)) == S_OK);
        EXPECT(dd1->QueryInterface(kIID_IUnknown, reinterpret_cast<void**>(&uDd1)) == S_OK);
        EXPECT(dd2->QueryInterface(kIID_IUnknown, reinterpret_cast<void**>(&uDd2)) == S_OK);
        EXPECT(d3d->QueryInterface(kIID_IUnknown, reinterpret_cast<void**>(&uD3d)) == S_OK);
        EXPECT(uDd7 != nullptr && uDd7 == uDd1 && uDd1 == uDd2 && uDd2 == uD3d);
        if (uD3d) uD3d->Release();
        if (uDd2) uDd2->Release();
        if (uDd1) uDd1->Release();
        if (uDd7) uDd7->Release();

        // Symmetric QI back from IDirect3D7 to IDirectDraw7 / IDirectDraw2 / IDirectDraw.
        IDirectDraw7* backDd7 = nullptr;
        IDirectDraw2* backDd2 = nullptr;
        IDirectDraw* backDd1 = nullptr;
        EXPECT(d3d->QueryInterface(kIID_IDirectDraw7, reinterpret_cast<void**>(&backDd7)) == kDD_OK && backDd7 == dd7);
        EXPECT(d3d->QueryInterface(kIID_IDirectDraw2, reinterpret_cast<void**>(&backDd2)) == kDD_OK && backDd2 == dd2);
        EXPECT(d3d->QueryInterface(kIID_IDirectDraw, reinterpret_cast<void**>(&backDd1)) == kDD_OK && backDd1 == dd1);
        if (backDd1) backDd1->Release();
        if (backDd2) backDd2->Release();
        if (backDd7) backDd7->Release();

        // 2. EnumDevices returns stable IID_IDirect3DTnLHalDevice with full HW T&L caps.
        EXPECT(d3d->EnumDevices(nullptr, nullptr) == kDDERR_INVALIDPARAMS);

        struct DevCapture {
            int count = 0;
            std::string desc;
            std::string name;
            D3DDEVICEDESC7 caps{};
        } devCap{};

        auto enumDevCb = [](LPSTR descStr, LPSTR nameStr, D3DDEVICEDESC7* caps, LPVOID ctx) -> HRESULT {
            auto* c = static_cast<DevCapture*>(ctx);
            ++c->count;
            if (descStr) c->desc = descStr;
            if (nameStr) c->name = nameStr;
            if (caps) c->caps = *caps;
            return kD3DENUMRET_OK;
        };

        EXPECT(d3d->EnumDevices(enumDevCb, &devCap) == kD3D_OK);
        EXPECT(devCap.count == 1);
        EXPECT(!devCap.desc.empty() && !ContainsEmDash(devCap.desc));
        EXPECT(!devCap.name.empty() && !ContainsEmDash(devCap.name));
        EXPECT(GuidEquals(devCap.caps.deviceGUID, kIID_IDirect3DTnLHalDevice));
        EXPECT((devCap.caps.dwDevCaps & kD3DDEVCAPS_HWRASTERIZATION) != 0u);
        EXPECT((devCap.caps.dwDevCaps & kD3DDEVCAPS_HWTRANSFORMANDLIGHT) != 0u);
        EXPECT(devCap.caps.dwMaxTextureWidth >= 4096u && devCap.caps.dwMaxTextureHeight >= 4096u);
        EXPECT(devCap.caps.dwMaxActiveLights == 8u);
        EXPECT(devCap.caps.wMaxTextureBlendStages == 2u);
        EXPECT(devCap.caps.wMaxSimultaneousTextures == 2u);
        EXPECT((devCap.caps.dwDeviceZBufferBitDepth & (kDDBD_16 | kDDBD_24 | kDDBD_32)) ==
               (kDDBD_16 | kDDBD_24 | kDDBD_32));
        EXPECT((devCap.caps.dwTextureOpCaps & (kD3DTEXOPCAPS_SELECTARG1 | kD3DTEXOPCAPS_MODULATE | kD3DTEXOPCAPS_MODULATE2X)) ==
               (kD3DTEXOPCAPS_SELECTARG1 | kD3DTEXOPCAPS_MODULATE | kD3DTEXOPCAPS_MODULATE2X));
        EXPECT(devCap.caps.dpcTriCaps.dwSize == sizeof(D3DPRIMCAPS));
        EXPECT((devCap.caps.dpcTriCaps.dwZCmpCaps & kD3DPCMPCAPS_LESSEQUAL) != 0u);
        EXPECT((devCap.caps.dpcTriCaps.dwSrcBlendCaps & kD3DPBLENDCAPS_SRCALPHA) != 0u);
        EXPECT((devCap.caps.dpcTriCaps.dwDestBlendCaps & kD3DPBLENDCAPS_INVSRCALPHA) != 0u);

        // 3. EnumZBufferFormats (Z16, Z24, Z32, DDPF_ZBUFFER = 0x400 + early cancel).
        EXPECT(d3d->EnumZBufferFormats(kIID_IDirect3DTnLHalDevice, nullptr, nullptr) == kDDERR_INVALIDPARAMS);
        auto dummyZCb = [](DDPIXELFORMAT*, LPVOID) -> HRESULT { return kD3DENUMRET_OK; };
        EXPECT(d3d->EnumZBufferFormats(kIID_IUnknown, dummyZCb, nullptr) == kD3DERR_INVALID_DEVICE);

        struct ZCapture {
            std::vector<DDPIXELFORMAT> formats;
            int cancelAfter = 0;
        } zCap{};

        auto enumZCb = [](DDPIXELFORMAT* pf, LPVOID ctx) -> HRESULT {
            auto* c = static_cast<ZCapture*>(ctx);
            if (pf) c->formats.push_back(*pf);
            if (c->cancelAfter > 0 && static_cast<int>(c->formats.size()) >= c->cancelAfter) {
                return kD3DENUMRET_CANCEL;
            }
            return kD3DENUMRET_OK;
        };

        EXPECT(d3d->EnumZBufferFormats(kIID_IDirect3DTnLHalDevice, enumZCb, &zCap) == kD3D_OK);
        EXPECT(zCap.formats.size() == 3u);
        if (zCap.formats.size() == 3u) {
            EXPECT(zCap.formats[0].dwSize == sizeof(DDPIXELFORMAT) && zCap.formats[0].dwFlags == kDDPF_ZBUFFER && zCap.formats[0].dwZBufferBitDepth == 16u);
            EXPECT(zCap.formats[1].dwSize == sizeof(DDPIXELFORMAT) && zCap.formats[1].dwFlags == kDDPF_ZBUFFER && zCap.formats[1].dwZBufferBitDepth == 24u);
            EXPECT(zCap.formats[2].dwSize == sizeof(DDPIXELFORMAT) && zCap.formats[2].dwFlags == kDDPF_ZBUFFER && zCap.formats[2].dwZBufferBitDepth == 32u);
        }

        ZCapture cancelZ{};
        cancelZ.cancelAfter = 1;
        EXPECT(d3d->EnumZBufferFormats(kIID_IDirect3DTnLHalDevice, enumZCb, &cancelZ) == kD3D_OK);
        EXPECT(cancelZ.formats.size() == 1u);

        // 4. EvictManagedTextures & CreateDevice instantiation + validation.
        EXPECT(d3d->EvictManagedTextures() == kD3D_OK);

        auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
        D3D11BackendOptions warpOpts{};
        warpOpts.forceWarp = true;
        warpOpts.overrideVSync = true;
        warpOpts.vsyncValue = false;
        ddImpl->ConfigureD3D11Backend(warpOpts);

        const int64_t baselineDevs = Dx7Direct3DDevice::GetLiveDeviceCount();

        IDirect3DDevice7* devOut = nullptr;
        EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, nullptr, &devOut) == kDDERR_INVALIDPARAMS);

        // Depth-format surface must be rejected as a render target.
        DDSURFACEDESC2 zOnlyDesc{};
        zOnlyDesc.dwSize = sizeof(zOnlyDesc);
        zOnlyDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        zOnlyDesc.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY;
        zOnlyDesc.dwWidth = 64;
        zOnlyDesc.dwHeight = 64;
        zOnlyDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::Z24);
        IDirectDrawSurface7* zOnlySurf = nullptr;
        EXPECT(dd7->CreateSurface(&zOnlyDesc, &zOnlySurf, nullptr) == kDD_OK);
        if (zOnlySurf) {
            EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, zOnlySurf, &devOut) == kDDERR_INVALIDPIXELFORMAT);
            EXPECT(devOut == nullptr);
            zOnlySurf->Release();
        }

        DDSURFACEDESC2 rtDesc{};
        rtDesc.dwSize = sizeof(rtDesc);
        rtDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        rtDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE;
        rtDesc.dwWidth = 64;
        rtDesc.dwHeight = 64;
        rtDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::X8R8G8B8);
        IDirectDrawSurface7* rtSurf = nullptr;
        EXPECT(dd7->CreateSurface(&rtDesc, &rtSurf, nullptr) == kDD_OK);
        if (rtSurf) {
            EXPECT(d3d->CreateDevice(kIID_IUnknown, rtSurf, &devOut) == kD3DERR_INVALID_DEVICE);

            // Mismatched attached Z-buffer dimensions must fail CreateDevice.
            DDSURFACEDESC2 badZDesc{};
            badZDesc.dwSize = sizeof(badZDesc);
            badZDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
            badZDesc.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY;
            badZDesc.dwWidth = 32;
            badZDesc.dwHeight = 32;
            badZDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::Z16);
            IDirectDrawSurface7* badZSurf = nullptr;
            EXPECT(dd7->CreateSurface(&badZDesc, &badZSurf, nullptr) == kDD_OK);
            if (badZSurf) {
                EXPECT(rtSurf->AddAttachedSurface(badZSurf) == kDD_OK);
                EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, rtSurf, &devOut) == kDDERR_INVALIDPARAMS);
                EXPECT(devOut == nullptr);
                EXPECT(rtSurf->DeleteAttachedSurface(0u, badZSurf) == kDD_OK);
                badZSurf->Release();
            }

            EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, rtSurf, &devOut) == kD3D_OK);
            EXPECT(devOut != nullptr);
            if (devOut) {
                D3DDEVICEDESC7 devCaps{};
                EXPECT(devOut->GetCaps(&devCaps) == kD3D_OK);
                EXPECT(GuidEquals(devCaps.deviceGUID, kIID_IDirect3DTnLHalDevice));

                IDirect3D7* d3dFromDev = nullptr;
                EXPECT(devOut->GetDirect3D(&d3dFromDev) == kD3D_OK && d3dFromDev != nullptr);
                if (d3dFromDev) d3dFromDev->Release();

                IDirectDrawSurface7* curRt = nullptr;
                EXPECT(devOut->GetRenderTarget(&curRt) == kD3D_OK && curRt == rtSurf);
                if (curRt) curRt->Release();

                EXPECT(devOut->Release() == 0u);
                devOut = nullptr;
            }
            rtSurf->Release();
        }
        EXPECT(Dx7Direct3DDevice::GetLiveDeviceCount() == baselineDevs);
    }

    if (dd2) dd2->Release();
    if (dd1) dd1->Release();
    if (d3d) d3d->Release();
    EXPECT(dd7->Release() == 0u);
}

// ---------------------------------------------------------------------------
// Minimal IDirect3DDevice7 Stub for ProcessVertices Unit Tests
// ---------------------------------------------------------------------------

struct ProcessVerticesTestDevice final : public bw::dx7::IDirect3DDevice7 {
    bw::dx7::D3DMATRIX world{};
    bw::dx7::D3DMATRIX view{};
    bw::dx7::D3DMATRIX proj{};
    bw::dx7::D3DVIEWPORT7 viewport{0, 0, 800, 600, 0.0f, 1.0f};
    bw::dx7::D3DMATERIAL7 material{};
    bw::dx7::D3DLIGHT7 lights[8]{};
    BOOL lightEnabled[8]{};
    DWORD renderStates[256]{};
    bool renderStateSet[256]{};

    ProcessVerticesTestDevice() {
        auto setIdentity = [](bw::dx7::D3DMATRIX& m) {
            std::memset(&m, 0, sizeof(m));
            m.m[0][0] = 1.0f;
            m.m[1][1] = 1.0f;
            m.m[2][2] = 1.0f;
            m.m[3][3] = 1.0f;
        };
        setIdentity(world);
        setIdentity(view);
        setIdentity(proj);
        material.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
        material.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
    }

    void SetRs(DWORD state, DWORD val) {
        if (state < 256u) {
            renderStates[state] = val;
            renderStateSet[state] = true;
        }
    }

    void SetRsFloat(DWORD state, float fval) {
        DWORD bits = 0u;
        std::memcpy(&bits, &fval, sizeof(bits));
        SetRs(state, bits);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetCaps(bw::dx7::D3DDEVICEDESC7*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumTextureFormats(bw::dx7::LPD3DENUMPIXELFORMATSCALLBACK, LPVOID) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE BeginScene() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EndScene() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDirect3D(bw::dx7::IDirect3D7**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetRenderTarget(bw::dx7::IDirectDrawSurface7*, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetRenderTarget(bw::dx7::IDirectDrawSurface7**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Clear(DWORD, bw::dx7::D3DRECT*, DWORD, DWORD, float, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetTransform(DWORD t, bw::dx7::D3DMATRIX* m) override {
        if (!m) return E_INVALIDARG;
        if (t == bw::dx7::kD3DTRANSFORMSTATE_WORLD) world = *m;
        else if (t == bw::dx7::kD3DTRANSFORMSTATE_VIEW) view = *m;
        else if (t == bw::dx7::kD3DTRANSFORMSTATE_PROJECTION) proj = *m;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTransform(DWORD t, bw::dx7::D3DMATRIX* m) override {
        if (!m) return E_INVALIDARG;
        if (t == bw::dx7::kD3DTRANSFORMSTATE_WORLD) { *m = world; return S_OK; }
        if (t == bw::dx7::kD3DTRANSFORMSTATE_VIEW) { *m = view; return S_OK; }
        if (t == bw::dx7::kD3DTRANSFORMSTATE_PROJECTION) { *m = proj; return S_OK; }
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE SetViewport(bw::dx7::D3DVIEWPORT7* vp) override {
        if (!vp) return E_INVALIDARG;
        viewport = *vp;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE MultiplyTransform(DWORD, bw::dx7::D3DMATRIX*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetViewport(bw::dx7::D3DVIEWPORT7* vp) override {
        if (!vp) return E_INVALIDARG;
        *vp = viewport;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetMaterial(bw::dx7::D3DMATERIAL7* m) override {
        if (!m) return E_INVALIDARG;
        material = *m;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMaterial(bw::dx7::D3DMATERIAL7* m) override {
        if (!m) return E_INVALIDARG;
        *m = material;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetLight(DWORD idx, bw::dx7::D3DLIGHT7* l) override {
        if (!l || idx >= 8u) return E_INVALIDARG;
        lights[idx] = *l;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetLight(DWORD idx, bw::dx7::D3DLIGHT7* l) override {
        if (!l || idx >= 8u) return E_INVALIDARG;
        *l = lights[idx];
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetRenderState(DWORD s, DWORD v) override {
        SetRs(s, v);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRenderState(DWORD s, LPDWORD v) override {
        if (!v || s >= 256u || !renderStateSet[s]) return E_FAIL;
        *v = renderStates[s];
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EndStateBlock(LPDWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE PreLoad(bw::dx7::IDirectDrawSurface7*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawPrimitive(DWORD, DWORD, LPVOID, DWORD, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(DWORD, DWORD, LPVOID, DWORD, LPWORD, DWORD, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetClipStatus(bw::dx7::D3DCLIPSTATUS*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetClipStatus(bw::dx7::D3DCLIPSTATUS*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DrawPrimitiveStrided(DWORD, DWORD, bw::dx7::D3DDRAWPRIMITIVESTRIDEDDATA*, DWORD, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveStrided(DWORD, DWORD, bw::dx7::D3DDRAWPRIMITIVESTRIDEDDATA*, DWORD, LPWORD, DWORD, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DrawPrimitiveVB(DWORD, bw::dx7::IDirect3DVertexBuffer7*, DWORD, DWORD, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveVB(DWORD, bw::dx7::IDirect3DVertexBuffer7*, DWORD, DWORD, LPWORD, DWORD, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ComputeSphereVisibility(bw::dx7::D3DVECTOR*, float*, DWORD, DWORD, LPDWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD, bw::dx7::IDirectDrawSurface7**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD, bw::dx7::IDirectDrawSurface7*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD, DWORD, LPDWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD, DWORD, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ValidateDevice(LPDWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ApplyStateBlock(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CaptureStateBlock(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DeleteStateBlock(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateStateBlock(DWORD, LPDWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Load(bw::dx7::IDirectDrawSurface7*, LPPOINT, bw::dx7::IDirectDrawSurface7*, LPRECT, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LightEnable(DWORD idx, BOOL en) override {
        if (idx >= 8u) return E_INVALIDARG;
        lightEnabled[idx] = en;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD idx, BOOL* en) override {
        if (!en || idx >= 8u) return E_INVALIDARG;
        *en = lightEnabled[idx];
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD, float*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD, float*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetInfo(DWORD, LPVOID, DWORD) override { return E_NOTIMPL; }
};

// ---------------------------------------------------------------------------
// IDirect3DVertexBuffer7: All 11 FVFs, Lock/Unlock, Terrain & DXFX ProcessVertices
// ---------------------------------------------------------------------------

void TestVertexBufferAndProcessVertices() {
    using namespace bw::dx7;

    const int64_t baselineVb = Dx7VertexBuffer::GetLiveVertexBufferCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    IDirect3D7* d3d = nullptr;
    EXPECT(dd7->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);
    if (!d3d) {
        dd7->Release();
        return;
    }

    // 1. Verify exact FVF stride and CreateVertexBuffer across all 11 observed soa.exe FVFs.
    struct FvfExpected {
        DWORD fvf;
        uint32_t stride;
    };
    const FvfExpected kObservedFvfs[] = {
        {0x002u, 12u},
        {0x042u, 16u},
        {0x044u, 20u},
        {0x052u, 28u},
        {0x084u, 20u},
        {0x112u, 32u},
        {0x142u, 24u},
        {0x144u, 28u},
        {0x1C4u, 32u},
        {0x252u, 44u},
        {0x2C4u, 40u},
    };

    for (const FvfExpected& entry : kObservedFvfs) {
        EXPECT(ComputeFvfStride(entry.fvf) == entry.stride);

        D3DVERTEXBUFFERDESC desc{};
        desc.dwSize = sizeof(desc);
        desc.dwCaps = kD3DVBCAPS_WRITEONLY;
        desc.dwFVF = entry.fvf;
        desc.dwNumVertices = 16u;

        IDirect3DVertexBuffer7* vb = nullptr;
        EXPECT(d3d->CreateVertexBuffer(&desc, &vb, 0u) == kD3D_OK && vb != nullptr);
        if (vb) {
            D3DVERTEXBUFFERDESC gotDesc{};
            EXPECT(vb->GetVertexBufferDesc(&gotDesc) == kD3D_OK);
            EXPECT(gotDesc.dwFVF == entry.fvf && gotDesc.dwNumVertices == 16u);

            void* ptr = nullptr;
            DWORD byteSize = 0u;
            EXPECT(vb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY | kDDLOCK_DISCARDCONTENTS, &ptr, &byteSize) == kD3D_OK);
            EXPECT(ptr != nullptr && byteSize == 16u * entry.stride);
            // Same-thread re-entrant Lock and idempotent duplicate Unlock succeed (S2-15: retail D3D7 behavior).
            void* ptr2 = nullptr;
            EXPECT(vb->Lock(kDDLOCK_WRITEONLY, &ptr2, nullptr) == kD3D_OK);
            EXPECT(ptr2 == ptr);
            EXPECT(vb->Unlock() == kD3D_OK);
            EXPECT(vb->Unlock() == kD3D_OK);
            EXPECT(vb->Optimize(nullptr, 0u) == kD3D_OK);
            vb->Release();
        }
    }

    // Invalid FVF rejection (0 and XYZRHW | NORMAL).
    {
        D3DVERTEXBUFFERDESC badDesc{};
        badDesc.dwSize = sizeof(badDesc);
        badDesc.dwFVF = kD3DFVF_XYZRHW | kD3DFVF_NORMAL;
        badDesc.dwNumVertices = 4u;
        IDirect3DVertexBuffer7* badVb = nullptr;
        EXPECT(d3d->CreateVertexBuffer(&badDesc, &badVb, 0u) == kD3DERR_INVALIDVERTEXTYPE);
        EXPECT(badVb == nullptr);
    }

    // Standard LH perspective projection helper (fovy=90deg, aspect=1, zn=1, zf=101).
    D3DMATRIX persp{};
    persp.m[0][0] = 1.0f;
    persp.m[1][1] = 1.0f;
    persp.m[2][2] = 101.0f / 100.0f;
    persp.m[2][3] = 1.0f;
    persp.m[3][2] = -101.0f / 100.0f;

    // 2. Terrain Path (0x252 -> 0x2C4, D3DVOP_TRANSFORM | D3DVOP_LIGHT | D3DVOP_CLIP).
    {
        struct TerrainSrcVert {
            float x, y, z;
            float nx, ny, nz;
            DWORD diffuse;
            float u0, v0;
            float u1, v1;
        };
        static_assert(sizeof(TerrainSrcVert) == 44, "0x252 terrain vertex stride");

        struct TerrainDstVert {
            float sx, sy, sz, rhw;
            DWORD diffuse;
            DWORD specular;
            float u0, v0;
            float u1, v1;
        };
        static_assert(sizeof(TerrainDstVert) == 40, "0x2C4 terrain output stride");

        D3DVERTEXBUFFERDESC srcDesc{sizeof(D3DVERTEXBUFFERDESC), 0u, 0x252u, 4u};
        D3DVERTEXBUFFERDESC dstDesc{sizeof(D3DVERTEXBUFFERDESC), kD3DVBCAPS_SYSTEMMEMORY, 0x2C4u, 4u};
        IDirect3DVertexBuffer7* srcVb = nullptr;
        IDirect3DVertexBuffer7* dstVb = nullptr;
        EXPECT(d3d->CreateVertexBuffer(&srcDesc, &srcVb, 0u) == kD3D_OK);
        EXPECT(d3d->CreateVertexBuffer(&dstDesc, &dstVb, 0u) == kD3D_OK);

        if (srcVb && dstVb) {
            void* rawSrc = nullptr;
            EXPECT(srcVb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY, &rawSrc, nullptr) == kD3D_OK);
            auto* sv = static_cast<TerrainSrcVert*>(rawSrc);
            // Vertex 0: center (0, 0, 10), normal +Y, white diffuse, UV0=(0.25, 0.5), UV1=(0.75, 0.125)
            sv[0] = {0.0f, 0.0f, 10.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 0.25f, 0.5f, 0.75f, 0.125f};
            // Vertex 1: right-top (5, 5, 10), normal -Y (facing away from sun -> ambient only)
            sv[1] = {5.0f, 5.0f, 10.0f, 0.0f, -1.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f, 0.5f, 0.5f};
            // Vertex 2: left-bottom (-5, -5, 20), tilted normal (0, 0.6, 0.8)
            sv[2] = {-5.0f, -5.0f, 20.0f, 0.0f, 0.6f, 0.8f, 0x80FFFFFFu, 0.0f, 1.0f, 0.2f, 0.8f};
            sv[3] = {0.0f, 0.0f, 50.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 0.5f, 0.5f, 0.1f, 0.9f};
            EXPECT(srcVb->Unlock() == kD3D_OK);

            ProcessVerticesTestDevice dev;
            dev.proj = persp;
            dev.viewport = {0u, 0u, 800u, 600u, 0.0f, 1.0f};
            dev.SetRs(kD3DRENDERSTATE_LIGHTING, TRUE);
            dev.SetRs(kD3DRENDERSTATE_AMBIENT, 0xFF333333u); // ~0.2 ambient
            dev.SetRs(kD3DRENDERSTATE_FOGENABLE, TRUE);
            dev.SetRs(kD3DRENDERSTATE_FOGVERTEXMODE, kD3DFOG_EXP2);
            dev.SetRsFloat(kD3DRENDERSTATE_FOGDENSITY, 0.01f);

            D3DLIGHT7 sun{};
            sun.dltType = kD3DLIGHT_DIRECTIONAL;
            sun.dcvDiffuse = {0.8f, 0.4f, 0.0f, 1.0f};
            sun.dvDirection = {0.0f, -1.0f, 0.0f}; // Shining straight down (-Y)
            dev.SetLight(0u, &sun);
            dev.LightEnable(0u, TRUE);

            const DWORD terrainOp = kD3DVOP_TRANSFORM | kD3DVOP_LIGHT | kD3DVOP_CLIP;
            EXPECT(dstVb->ProcessVertices(terrainOp, 0u, 4u, srcVb, 0u, &dev, 0u) == kD3D_OK);

            // Verify CPU buffer contents via Lock(READONLY).
            void* rawDst = nullptr;
            EXPECT(dstVb->Lock(kDDLOCK_READONLY | kDDLOCK_WAIT, &rawDst, nullptr) == kD3D_OK);
            const auto* dv = static_cast<const TerrainDstVert*>(rawDst);

            // Vertex 0: (0,0,10) -> ndc=(0,0) -> sx=400, sy=300, rhw=0.1
            EXPECT(std::fabs(dv[0].sx - 400.0f) < 0.01f);
            EXPECT(std::fabs(dv[0].sy - 300.0f) < 0.01f);
            EXPECT(std::fabs(dv[0].rhw - 0.1f) < 0.0001f);
            // Vertex 0 lit color: ambient(0.2) + sun(0.8, 0.4, 0.0) * 1.0 -> R~255, G~153, B~51
            const uint8_t r0 = static_cast<uint8_t>((dv[0].diffuse >> 16) & 0xFFu);
            const uint8_t g0 = static_cast<uint8_t>((dv[0].diffuse >> 8) & 0xFFu);
            const uint8_t b0 = static_cast<uint8_t>(dv[0].diffuse & 0xFFu);
            EXPECT(r0 >= 253u && std::abs(static_cast<int>(g0) - 153) <= 2 && std::abs(static_cast<int>(b0) - 51) <= 2);
            // Vertex 0 EXP2 fog at z=10, density=0.01 -> exp(-(0.1)^2) = 0.99005 -> byte ~252
            const uint8_t fog0 = static_cast<uint8_t>((dv[0].specular >> 24) & 0xFFu);
            EXPECT(std::abs(static_cast<int>(fog0) - 252) <= 2);
            // Vertex 0 UV0 and UV1 copied verbatim.
            EXPECT(std::fabs(dv[0].u0 - 0.25f) < 1e-6f && std::fabs(dv[0].v0 - 0.5f) < 1e-6f);
            EXPECT(std::fabs(dv[0].u1 - 0.75f) < 1e-6f && std::fabs(dv[0].v1 - 0.125f) < 1e-6f);

            // Vertex 1: (5,5,10) -> ndc=(+0.5,+0.5) -> sx=600, sy=150; normal -Y -> ambient only (~51,51,51).
            EXPECT(std::fabs(dv[1].sx - 600.0f) < 0.01f);
            EXPECT(std::fabs(dv[1].sy - 150.0f) < 0.01f);
            EXPECT(std::abs(static_cast<int>((dv[1].diffuse >> 16) & 0xFFu) - 51) <= 2);

            // Vertex 3: z=50, density=0.01 -> exp(-(0.5)^2) = 0.7788 -> byte ~199 (stronger fog than z=10).
            const uint8_t fog3 = static_cast<uint8_t>((dv[3].specular >> 24) & 0xFFu);
            EXPECT(std::abs(static_cast<int>(fog3) - 199) <= 2);
            EXPECT(fog3 < fog0);

            EXPECT(dstVb->Unlock() == kD3D_OK);

            // Verify ProcessVerticesLink recorded for D3D11 world-space terrain rendering.
            Dx7VertexBuffer* srcImpl = Dx7VertexBuffer::FromInterface(srcVb);
            Dx7VertexBuffer* dstImpl = Dx7VertexBuffer::FromInterface(dstVb);
            ProcessVerticesLink link{};
            EXPECT(dstImpl->AcquireProcessVerticesLink(link));
            EXPECT(link.srcVb == srcImpl);
            EXPECT(link.srcStartIndex == 0u && link.destStartIndex == 0u && link.vertexCount == 4u);
            EXPECT(link.srcGen == srcImpl->GetDirtyGeneration());
            EXPECT(link.vertexOp == terrainOp);
            EXPECT(std::fabs(link.proj.m[2][3] - 1.0f) < 1e-6f);
            if (link.srcVb) link.srcVb->Release();

            // Mutating srcVb invalidates the link via srcGen mismatch.
            void* mutSrc = nullptr;
            EXPECT(srcVb->Lock(kDDLOCK_WRITEONLY, &mutSrc, nullptr) == kD3D_OK);
            EXPECT(srcVb->Unlock() == kD3D_OK);
            ProcessVerticesLink staleLink{};
            EXPECT(!dstImpl->AcquireProcessVerticesLink(staleLink));

            // Re-run ProcessVertices, then mutating dstVb directly clears the link.
            EXPECT(dstVb->ProcessVertices(terrainOp, 0u, 4u, srcVb, 0u, &dev, 0u) == kD3D_OK);
            EXPECT(dstImpl->AcquireProcessVerticesLink(link));
            if (link.srcVb) link.srcVb->Release();

            void* mutDst = nullptr;
            EXPECT(dstVb->Lock(kDDLOCK_WRITEONLY, &mutDst, nullptr) == kD3D_OK);
            EXPECT(dstVb->Unlock() == kD3D_OK);
            EXPECT(!dstImpl->AcquireProcessVerticesLink(staleLink));
        }

        if (dstVb) dstVb->Release();
        if (srcVb) srcVb->Release();
    }

    // 3. DXFX Path (0x002 -> 0x084, D3DVOP_TRANSFORM -> immediate Lock(READONLY)).
    {
        struct DxfxSrcVert {
            float x, y, z;
        };
        static_assert(sizeof(DxfxSrcVert) == 12, "0x002 DXFX source stride");

        struct DxfxDstVert {
            float sx, sy, sz, rhw;
            DWORD specular;
        };
        static_assert(sizeof(DxfxDstVert) == 20, "0x084 DXFX output stride");

        D3DVERTEXBUFFERDESC srcDesc{sizeof(D3DVERTEXBUFFERDESC), kD3DVBCAPS_SYSTEMMEMORY, 0x002u, 3u};
        D3DVERTEXBUFFERDESC dstDesc{sizeof(D3DVERTEXBUFFERDESC), kD3DVBCAPS_SYSTEMMEMORY, 0x084u, 3u};
        IDirect3DVertexBuffer7* srcVb = nullptr;
        IDirect3DVertexBuffer7* dstVb = nullptr;
        EXPECT(d3d->CreateVertexBuffer(&srcDesc, &srcVb, 0u) == kD3D_OK);
        EXPECT(d3d->CreateVertexBuffer(&dstDesc, &dstVb, 0u) == kD3D_OK);

        if (srcVb && dstVb) {
            void* rawSrc = nullptr;
            EXPECT(srcVb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY, &rawSrc, nullptr) == kD3D_OK);
            auto* sv = static_cast<DxfxSrcVert*>(rawSrc);
            sv[0] = {0.0f, 0.0f, 0.0f};   // +world(0,0,10) -> (0,0,10) -> viewport center
            sv[1] = {-5.0f, 5.0f, 0.0f};  // +world(0,0,10) -> (-5,5,10) -> ndc(-0.5,+0.5)
            sv[2] = {10.0f, -10.0f, 10.0f}; // +world(0,0,10) -> (10,-10,20) -> ndc(+0.5,-0.5)
            EXPECT(srcVb->Unlock() == kD3D_OK);

            ProcessVerticesTestDevice dev;
            dev.world.m[3][2] = 10.0f; // Translate +10 along Z
            dev.proj = persp;
            dev.viewport = {100u, 50u, 640u, 480u, 0.0f, 1.0f};

            EXPECT(dstVb->ProcessVertices(kD3DVOP_TRANSFORM, 0u, 3u, srcVb, 0u, &dev, 0u) == kD3D_OK);

            void* rawDst = nullptr;
            EXPECT(dstVb->Lock(kDDLOCK_READONLY | kDDLOCK_WAIT, &rawDst, nullptr) == kD3D_OK);
            const auto* dv = static_cast<const DxfxDstVert*>(rawDst);

            // v0: ndc(0, 0) in viewport(100, 50, 640, 480) -> sx=420, sy=290, rhw=0.1
            EXPECT(std::fabs(dv[0].sx - 420.0f) < 0.01f);
            EXPECT(std::fabs(dv[0].sy - 290.0f) < 0.01f);
            EXPECT(std::fabs(dv[0].rhw - 0.1f) < 0.0001f);
            EXPECT((dv[0].specular >> 24) == 0xFFu);

            // v1: ndc(-0.5, +0.5) -> sx = 100 + 0.25*640 = 260, sy = 50 + 0.25*480 = 170
            EXPECT(std::fabs(dv[1].sx - 260.0f) < 0.01f);
            EXPECT(std::fabs(dv[1].sy - 170.0f) < 0.01f);

            // v2: ndc(+0.5, -0.5) -> sx = 100 + 0.75*640 = 580, sy = 50 + 0.75*480 = 410, rhw=0.05
            EXPECT(std::fabs(dv[2].sx - 580.0f) < 0.01f);
            EXPECT(std::fabs(dv[2].sy - 410.0f) < 0.01f);
            EXPECT(std::fabs(dv[2].rhw - 0.05f) < 0.0001f);

            EXPECT(dstVb->Unlock() == kD3D_OK);
        }

        if (dstVb) dstVb->Release();
        if (srcVb) srcVb->Release();
    }

    d3d->Release();
    dd7->Release();
    EXPECT(Dx7VertexBuffer::GetLiveVertexBufferCount() == baselineVb);
}

// ---------------------------------------------------------------------------
// Headless D3D11 WARP Tests: GPU-Authoritative RTT, Readback, Flip & Zero-Stall Blt
// ---------------------------------------------------------------------------

void TestD3D11WarpGpuAuthoritativeCoherence() {
    using namespace bw::dx7;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    HiddenTestWindow win;
    EXPECT(win.Create(128, 96));
    if (!win.hwnd) return;

    auto fillSolidArgb32 = [](IDirectDrawSurface7* surf, uint32_t argb) {
        DDSURFACEDESC2 ld{};
        ld.dwSize = sizeof(ld);
        if (surf->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) != kDD_OK) return false;
        for (DWORD y = 0; y < ld.dwHeight; ++y) {
            auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
            for (DWORD x = 0; x < ld.dwWidth; ++x) {
                row[x] = argb;
            }
        }
        return surf->Unlock(nullptr) == kDD_OK;
    };

    // --- Part A: RTT GPU-authoritative preservation, readable Lock/GetDC/Blt readback & Discard skip ---
    {
        IDirectDraw7* dd7 = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
        if (!dd7) return;

        auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
        D3D11BackendOptions opts{};
        opts.forceWarp = true;
        opts.overrideVSync = true;
        opts.vsyncValue = false;
        ddImpl->ConfigureD3D11Backend(opts);
        D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
        EXPECT(backend != nullptr);

        auto createTex32 = [&](DWORD w, DWORD h, DWORD caps) -> IDirectDrawSurface7* {
            DDSURFACEDESC2 d{};
            d.dwSize = sizeof(d);
            d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
            d.ddsCaps.dwCaps = caps;
            d.dwWidth = w;
            d.dwHeight = h;
            d.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
            IDirectDrawSurface7* s = nullptr;
            EXPECT(dd7->CreateSurface(&d, &s, nullptr) == kDD_OK);
            return s;
        };

        IDirectDrawSurface7* srcColor = createTex32(32, 32, kDDSCAPS_OFFSCREENPLAIN);
        IDirectDrawSurface7* rtt = createTex32(32, 32, kDDSCAPS_TEXTURE | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY);
        IDirectDrawSurface7* bltDst = createTex32(32, 32, kDDSCAPS_OFFSCREENPLAIN);

        if (backend && srcColor && rtt && bltDst) {
            Dx7Surface* srcImpl = Dx7Surface::FromInterface(srcColor);
            Dx7Surface* rttImpl = Dx7Surface::FromInterface(rtt);

            // Seed rtt CPU pixels with RED, then render GREEN onto rtt via GPU.
            EXPECT(fillSolidArgb32(rtt, 0xFFFF0000u));
            EXPECT(fillSolidArgb32(srcColor, 0xFF00FF00u));
            EXPECT(backend->RenderSurfaceToSurface(srcImpl, rttImpl, nullptr, nullptr));
            EXPECT(rttImpl->IsGpuAuthoritative());

            // Simulate a dirty-gen bump and call SyncSurfaceTexture -> GPU mip 0 must STAY GREEN.
            EXPECT(rtt->ChangeUniquenessValue() == kDD_OK);
            EXPECT(backend->SyncSurfaceTexture(rttImpl) != nullptr);
            std::vector<uint8_t> rb;
            uint32_t rw = 0, rh = 0;
            EXPECT(backend->ReadbackTexture2D(rttImpl->GetGpuTexture(), 0u, rb, rw, rh));
            EXPECT(PixelNear(&rb[(16 * rw + 16) * 4], 0, 255, 0, 255));

            // Readable CPU Lock triggers GPU -> CPU readback and clears gpuAuthoritative.
            const uint64_t rbCountBefore = backend->GetStats().gpuReadbacks;
            DDSURFACEDESC2 ld{};
            ld.dwSize = sizeof(ld);
            EXPECT(rtt->Lock(nullptr, &ld, kDDLOCK_READONLY | kDDLOCK_WAIT, nullptr) == kDD_OK);
            EXPECT(*reinterpret_cast<const uint32_t*>(ld.lpSurface) == 0xFF00FF00u);
            EXPECT(rtt->Unlock(nullptr) == kDD_OK);
            EXPECT(backend->GetStats().gpuReadbacks == rbCountBefore + 1u);
            EXPECT(!rttImpl->IsGpuAuthoritative());

            // Subsequent SyncSurfaceTexture must not perform a redundant upload after readonly Lock.
            const uint64_t uploadsAfterRb = backend->GetStats().mipUploads;
            EXPECT(backend->SyncSurfaceTexture(rttImpl) != nullptr);
            EXPECT(backend->GetStats().mipUploads == uploadsAfterRb);

            // Render BLUE onto rtt -> GetDC reads back BLUE first, draws WHITE bar, ReleaseDC updates CPU.
            EXPECT(fillSolidArgb32(srcColor, 0xFF0000FFu));
            EXPECT(backend->RenderSurfaceToSurface(srcImpl, rttImpl, nullptr, nullptr));
            EXPECT(rttImpl->IsGpuAuthoritative());

            HDC hdc = nullptr;
            EXPECT(rtt->GetDC(&hdc) == kDD_OK && hdc != nullptr);
            if (hdc) {
                HBRUSH whiteBrush = CreateSolidBrush(RGB(255, 255, 255));
                RECT bar{0, 0, 8, 8};
                FillRect(hdc, &bar, whiteBrush);
                DeleteObject(whiteBrush);
                EXPECT(rtt->ReleaseDC(hdc) == kDD_OK);
            }
            EXPECT(!rttImpl->IsGpuAuthoritative());
            EXPECT(backend->SyncSurfaceTexture(rttImpl) != nullptr);
            EXPECT(backend->ReadbackTexture2D(rttImpl->GetGpuTexture(), 0u, rb, rw, rh));
            EXPECT(PixelNear(&rb[(2 * rw + 2) * 4], 255, 255, 255, 255));
            EXPECT(PixelNear(&rb[(24 * rw + 24) * 4], 0, 0, 255, 255));

            // Render YELLOW onto rtt -> software Blt from rtt to bltDst reads back YELLOW.
            EXPECT(fillSolidArgb32(srcColor, 0xFFFFFF00u));
            EXPECT(backend->RenderSurfaceToSurface(srcImpl, rttImpl, nullptr, nullptr));
            EXPECT(rttImpl->IsGpuAuthoritative());
            EXPECT(bltDst->Blt(nullptr, rtt, nullptr, kDDBLT_WAIT, nullptr) == kDD_OK);
            EXPECT(!rttImpl->IsGpuAuthoritative());

            ld = {};
            ld.dwSize = sizeof(ld);
            EXPECT(bltDst->Lock(nullptr, &ld, kDDLOCK_READONLY, nullptr) == kDD_OK);
            EXPECT(*reinterpret_cast<const uint32_t*>(ld.lpSurface) == 0xFFFFFF00u);
            EXPECT(bltDst->Unlock(nullptr) == kDD_OK);

            // Full-surface Lock(WRITEONLY | DISCARDCONTENTS) skips GPU -> CPU readback.
            EXPECT(backend->RenderSurfaceToSurface(srcImpl, rttImpl, nullptr, nullptr));
            EXPECT(rttImpl->IsGpuAuthoritative());
            const uint64_t rbBeforeDiscard = backend->GetStats().gpuReadbacks;
            ld = {};
            ld.dwSize = sizeof(ld);
            EXPECT(rtt->Lock(nullptr, &ld, kDDLOCK_WRITEONLY | kDDLOCK_DISCARDCONTENTS, nullptr) == kDD_OK);
            EXPECT(backend->GetStats().gpuReadbacks == rbBeforeDiscard);
            EXPECT(!rttImpl->IsGpuAuthoritative());
            for (DWORD y = 0; y < ld.dwHeight; ++y) {
                auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
                for (DWORD x = 0; x < ld.dwWidth; ++x) row[x] = 0xFFFF00FFu;
            }
            EXPECT(rtt->Unlock(nullptr) == kDD_OK);
            EXPECT(backend->SyncSurfaceTexture(rttImpl) != nullptr);
            EXPECT(backend->ReadbackTexture2D(rttImpl->GetGpuTexture(), 0u, rb, rw, rh));
            EXPECT(PixelNear(&rb[(8 * rw + 8) * 4], 255, 0, 255, 255));
        }

        if (bltDst) bltDst->Release();
        if (rtt) rtt->Release();
        if (srcColor) srcColor->Release();
        dd7->Release();
    }

    // --- Part B: GPU-authoritative Flip() swaps GPU handles cleanly without CPU clobber or readback ---
    {
        IDirectDraw7* dd7 = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
        if (!dd7) return;

        auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
        D3D11BackendOptions opts{};
        opts.forceWarp = true;
        opts.overrideVSync = true;
        opts.vsyncValue = false;
        ddImpl->ConfigureD3D11Backend(opts);

        EXPECT(dd7->SetCooperativeLevel(win.hwnd, 0x0080u) == kDD_OK);
        EXPECT(dd7->SetCooperativeLevel(win.hwnd, 0x0D53u) == kDD_OK);
        EXPECT(dd7->SetDisplayMode(320, 240, 32, 60, 0) == kDD_OK);

        DDSURFACEDESC2 priDesc{};
        priDesc.dwSize = sizeof(priDesc);
        priDesc.dwFlags = kDDSD_CAPS | kDDSD_BACKBUFFERCOUNT;
        priDesc.ddsCaps.dwCaps = kDDSCAPS_PRIMARYSURFACE | kDDSCAPS_FLIP | kDDSCAPS_COMPLEX | kDDSCAPS_3DDEVICE;
        priDesc.dwBackBufferCount = 1;
        IDirectDrawSurface7* primary = nullptr;
        EXPECT(dd7->CreateSurface(&priDesc, &primary, nullptr) == kDD_OK);

        IDirectDrawSurface7* backbuf = nullptr;
        if (primary) {
            DDSCAPS2 bbCaps{};
            bbCaps.dwCaps = kDDSCAPS_BACKBUFFER;
            EXPECT(primary->GetAttachedSurface(&bbCaps, &backbuf) == kDD_OK);
        }

        DDSURFACEDESC2 srcDesc{};
        srcDesc.dwSize = sizeof(srcDesc);
        srcDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        srcDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN;
        srcDesc.dwWidth = 320;
        srcDesc.dwHeight = 240;
        srcDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* cyanSrc = nullptr;
        EXPECT(dd7->CreateSurface(&srcDesc, &cyanSrc, nullptr) == kDD_OK);

        D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
        if (backend && primary && backbuf && cyanSrc) {
            EXPECT(fillSolidArgb32(cyanSrc, 0xFF00DCEEu));
            Dx7Surface* priImpl = Dx7Surface::FromInterface(primary);
            Dx7Surface* backImpl = Dx7Surface::FromInterface(backbuf);
            Dx7Surface* srcImpl = Dx7Surface::FromInterface(cyanSrc);

            // Render cyan into backbuf on GPU (backbuf CPU pixels stay stale black!).
            EXPECT(backend->RenderSurfaceToSurface(srcImpl, backImpl, nullptr, nullptr));
            EXPECT(backImpl->IsGpuAuthoritative());

            const uint64_t rbBeforeFlip = backend->GetStats().gpuReadbacks;
            EXPECT(primary->Flip(nullptr, kDDFLIP_WAIT | kDDFLIP_NOVSYNC) == kDD_OK);
            EXPECT(backend->GetStats().gpuReadbacks == rbBeforeFlip); // Zero readback!
            EXPECT(priImpl->IsGpuAuthoritative());

            std::vector<uint8_t> rb;
            uint32_t rw = 0, rh = 0;
            EXPECT(backend->ReadbackSwapChainBackBuffer(rb, rw, rh));
            EXPECT(rw == 320u && rh == 240u);
            EXPECT(PixelNear(&rb[(120 * rw + 160) * 4], 0, 220, 238, 255));
        }

        if (cyanSrc) cyanSrc->Release();
        if (backbuf) backbuf->Release();
        if (primary) primary->Release();
        dd7->Release();
    }

    // --- Part C: Zero-stall windowed primary->Blt(..., gpuAuthBackbuf, ...) ---
    {
        IDirectDraw7* dd7 = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
        if (!dd7) return;

        auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
        D3D11BackendOptions opts{};
        opts.forceWarp = true;
        opts.overrideVSync = true;
        opts.vsyncValue = false;
        ddImpl->ConfigureD3D11Backend(opts);

        EXPECT(dd7->SetCooperativeLevel(win.hwnd, 0x0080u) == kDD_OK);
        EXPECT(dd7->SetCooperativeLevel(win.hwnd, 0x0808u) == kDD_OK);

        DDSURFACEDESC2 priDesc{};
        priDesc.dwSize = sizeof(priDesc);
        priDesc.dwFlags = kDDSD_CAPS;
        priDesc.ddsCaps.dwCaps = kDDSCAPS_PRIMARYSURFACE;
        IDirectDrawSurface7* primary = nullptr;
        EXPECT(dd7->CreateSurface(&priDesc, &primary, nullptr) == kDD_OK);

        IDirectDrawClipper* clipper = nullptr;
        EXPECT(dd7->CreateClipper(0, &clipper, nullptr) == kDD_OK);
        if (primary && clipper) {
            EXPECT(clipper->SetHWnd(0, win.hwnd) == kDD_OK);
            EXPECT(primary->SetClipper(clipper) == kDD_OK);
            clipper->Release();
        }

        DDSURFACEDESC2 bbDesc{};
        bbDesc.dwSize = sizeof(bbDesc);
        bbDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        bbDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE;
        bbDesc.dwWidth = 128;
        bbDesc.dwHeight = 96;
        bbDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* backbuf = nullptr;
        EXPECT(dd7->CreateSurface(&bbDesc, &backbuf, nullptr) == kDD_OK);

        bbDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN;
        IDirectDrawSurface7* orangeSrc = nullptr;
        EXPECT(dd7->CreateSurface(&bbDesc, &orangeSrc, nullptr) == kDD_OK);

        D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
        if (backend && primary && backbuf && orangeSrc) {
            EXPECT(fillSolidArgb32(orangeSrc, 0xFFFF8000u));
            Dx7Surface* backImpl = Dx7Surface::FromInterface(backbuf);
            Dx7Surface* srcImpl = Dx7Surface::FromInterface(orangeSrc);

            // Render orange onto backbuf on GPU (CPU pixels stay stale black).
            EXPECT(backend->RenderSurfaceToSurface(srcImpl, backImpl, nullptr, nullptr));
            EXPECT(backImpl->IsGpuAuthoritative());

            RECT clientRc{};
            EXPECT(GetClientRect(win.hwnd, &clientRc) != FALSE);
            POINT tl{clientRc.left, clientRc.top};
            POINT br{clientRc.right, clientRc.bottom};
            ClientToScreen(win.hwnd, &tl);
            ClientToScreen(win.hwnd, &br);
            RECT screenDst{tl.x, tl.y, br.x, br.y};
            RECT srcRc{0, 0, 128, 96};

            const uint64_t rbBeforePresent = backend->GetStats().gpuReadbacks;
            EXPECT(primary->Blt(&screenDst, backbuf, &srcRc, kDDBLT_WAIT | kDDBLT_DDFX, nullptr) == kDD_OK);
            EXPECT(backend->GetStats().gpuReadbacks == rbBeforePresent); // Zero staging readback!
            EXPECT(backImpl->IsGpuAuthoritative());

            std::vector<uint8_t> rb;
            uint32_t rw = 0, rh = 0;
            EXPECT(backend->ReadbackSwapChainBackBuffer(rb, rw, rh));
            EXPECT(rw == 128u && rh == 96u);
            EXPECT(PixelNear(&rb[(48 * rw + 64) * 4], 255, 128, 0, 255));
        }

        if (orangeSrc) orangeSrc->Release();
        if (backbuf) backbuf->Release();
        if (primary) primary->Release();
        dd7->Release();
    }

    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

// ---------------------------------------------------------------------------
// Slice 2 Task 2 (S2-05): FFP State, StateBlockManager, State Cache, FVF
// Normalization, Dynamic Upload Rings, and Embedded HLSL Shaders (WARP)
// ---------------------------------------------------------------------------

void TestFfpStateDefaultsAndStateBlocks() {
    using namespace bw::dx7;

    static_assert(std::is_trivially_copyable_v<FfpState>, "FfpState must be trivially copyable POD");
    static_assert(std::is_standard_layout_v<FfpState>, "FfpState must have standard layout");

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();

    // 1. Verify D3D7 default state values.
    FfpState live = MakeDefaultFfpState(1024u, 768u, true);
    DWORD val = 0u;
    EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_ZENABLE, &val) == kD3D_OK && val == kD3DZB_TRUE);
    EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_ZWRITEENABLE, &val) == kD3D_OK && val == TRUE);
    EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_CULLMODE, &val) == kD3D_OK && val == kD3DCULL_CCW);
    EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_ZFUNC, &val) == kD3D_OK && val == kD3DCMP_LESSEQUAL);
    EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_FILLMODE, &val) == kD3D_OK && val == kD3DFILL_SOLID);
    EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_SHADEMODE, &val) == kD3D_OK && val == kD3DSHADE_GOURAUD);
    EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_ALPHABLENDENABLE, &val) == kD3D_OK && val == FALSE);
    EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_ALPHATESTENABLE, &val) == kD3D_OK && val == FALSE);
    EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_FOGENABLE, &val) == kD3D_OK && val == FALSE);
    EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_LIGHTING, &val) == kD3D_OK && val == TRUE);
    EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_COLORVERTEX, &val) == kD3D_OK && val == TRUE);
    EXPECT(GetLiveTextureStageState(live, 0u, kD3DTSS_COLOROP, &val) == kD3D_OK && val == kD3DTOP_MODULATE);
    EXPECT(GetLiveTextureStageState(live, 0u, kD3DTSS_ALPHAOP, &val) == kD3D_OK && val == kD3DTOP_SELECTARG1);
    EXPECT(GetLiveTextureStageState(live, 1u, kD3DTSS_COLOROP, &val) == kD3D_OK && val == kD3DTOP_DISABLE);
    EXPECT(live.viewport.dwWidth == 1024u && live.viewport.dwHeight == 768u);

    // 2. Verify kD3DTSS_ADDRESS updates both ADDRESSU and ADDRESSV.
    EXPECT(SetLiveTextureStageState(live, 0u, kD3DTSS_ADDRESS, kD3DTADDRESS_CLAMP) == kD3D_OK);
    EXPECT(GetLiveTextureStageState(live, 0u, kD3DTSS_ADDRESSU, &val) == kD3D_OK && val == kD3DTADDRESS_CLAMP);
    EXPECT(GetLiveTextureStageState(live, 0u, kD3DTSS_ADDRESSV, &val) == kD3D_OK && val == kD3DTADDRESS_CLAMP);
    EXPECT(GetLiveTextureStageState(live, 0u, kD3DTSS_ADDRESS, &val) == kD3D_OK && val == kD3DTADDRESS_CLAMP);

    // 3. Verify MultiplyLiveTransform order (M_passed * M_current).
    D3DMATRIX tA = MakeIdentityD3DMatrix();
    tA.m[3][0] = 10.0f;
    D3DMATRIX sB = MakeIdentityD3DMatrix();
    sB.m[0][0] = 2.0f;
    EXPECT(SetLiveTransform(live, kD3DTRANSFORMSTATE_WORLD, tA) == kD3D_OK);
    EXPECT(MultiplyLiveTransform(live, kD3DTRANSFORMSTATE_WORLD, sB) == kD3D_OK);
    D3DMATRIX combined{};
    EXPECT(GetLiveTransform(live, kD3DTRANSFORMSTATE_WORLD, &combined) == kD3D_OK);
    // (sB * tA) has row 0 = (2, 0, 0, 0), row 3 = (10, 0, 0, 1).
    EXPECT(std::fabs(combined.m[0][0] - 2.0f) < 1e-5f);
    EXPECT(std::fabs(combined.m[3][0] - 10.0f) < 1e-5f);

    // 4. Verify ValidateFfpDevice.
    DWORD numPasses = 0u;
    EXPECT(ValidateFfpDevice(live, nullptr) == kDDERR_INVALIDPARAMS);
    EXPECT(SetLiveTextureStageState(live, 0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE) == kD3D_OK);
    EXPECT(SetLiveTextureStageState(live, 1u, kD3DTSS_COLOROP, kD3DTOP_MODULATE2X) == kD3D_OK);
    EXPECT(ValidateFfpDevice(live, &numPasses) == kD3D_OK && numPasses == 1u);

    EXPECT(SetLiveTextureStageState(live, 1u, kD3DTSS_COLOROP, kD3DTOP_BUMPENVMAP) == kD3D_OK);
    EXPECT(ValidateFfpDevice(live, &numPasses) == kD3DERR_UNSUPPORTEDCOLOROPERATION && numPasses == 0u);
    EXPECT(SetLiveTextureStageState(live, 1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);

    // 5. Create real COM surfaces to verify StateBlock texture refcounting.
    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    auto makeTex = [&](IDirectDrawSurface7** outSurf) {
        DDSURFACEDESC2 d{};
        d.dwSize = sizeof(d);
        d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        d.ddsCaps.dwCaps = kDDSCAPS_TEXTURE;
        d.dwWidth = 8u;
        d.dwHeight = 8u;
        d.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
        return dd7->CreateSurface(&d, outSurf, nullptr);
    };

    IDirectDrawSurface7* texA = nullptr;
    IDirectDrawSurface7* texB = nullptr;
    IDirectDrawSurface7* texC = nullptr;
    EXPECT(makeTex(&texA) == kDD_OK && texA != nullptr);
    EXPECT(makeTex(&texB) == kDD_OK && texB != nullptr);
    EXPECT(makeTex(&texC) == kDD_OK && texC != nullptr);

    if (texA && texB && texC) {
        StateBlockManager sb;

        // Invalid handle / transition error codes.
        DWORD dummyHandle = 0u;
        EXPECT(sb.EndStateBlock(&dummyHandle) == kD3DERR_NOTINBEGINSTATEBLOCK);
        EXPECT(sb.ApplyStateBlock(0u, live) == kD3DERR_INVALIDSTATEBLOCK);
        EXPECT(sb.CaptureStateBlock(0u, live) == kD3DERR_INVALIDSTATEBLOCK);
        EXPECT(sb.DeleteStateBlock(0u) == kD3DERR_INVALIDSTATEBLOCK);
        EXPECT(sb.ApplyStateBlock(999u, live) == kD3DERR_INVALIDSTATEBLOCK);

        // Set initial live state before recording.
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);
        EXPECT(SetLiveTexture(live, 0u, texA) == kD3D_OK);
        EXPECT(SetLiveTexture(live, 1u, nullptr) == kD3D_OK);

        // Begin sparse delta recording: setters must NOT mutate live FfpState!
        EXPECT(sb.BeginStateBlock() == kD3D_OK);
        EXPECT(sb.BeginStateBlock() == kD3DERR_INBEGINSTATEBLOCK);
        EXPECT(sb.CreateStateBlock(kD3DSBT_ALL, live, &dummyHandle) == kD3DERR_INBEGINSTATEBLOCK);
        EXPECT(sb.ApplyStateBlock(1u, live) == kD3DERR_INBEGINSTATEBLOCK);
        EXPECT(sb.CaptureStateBlock(1u, live) == kD3DERR_INBEGINSTATEBLOCK);
        EXPECT(sb.DeleteStateBlock(1u) == kD3DERR_INBEGINSTATEBLOCK);

        EXPECT(DispatchSetRenderState(live, sb, kD3DRENDERSTATE_ALPHABLENDENABLE, TRUE) == kD3D_OK);
        EXPECT(DispatchSetRenderState(live, sb, kD3DRENDERSTATE_SRCBLEND, kD3DBLEND_SRCALPHA) == kD3D_OK);
        EXPECT(DispatchSetTextureStageState(live, sb, 0u, kD3DTSS_ADDRESS, kD3DTADDRESS_MIRROR) == kD3D_OK);
        // Overwrite recorded texture stage 0 from texB -> texC inside same block (texB must be released).
        EXPECT(DispatchSetTexture(live, sb, 0u, texB) == kD3D_OK);
        EXPECT(DispatchSetTexture(live, sb, 0u, texC) == kD3D_OK);

        // Confirm live state was NOT mutated while recording!
        EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_ALPHABLENDENABLE, &val) == kD3D_OK && val == FALSE);
        EXPECT(live.textures[0] == texA);

        DWORD sparseHandle = 0u;
        EXPECT(sb.EndStateBlock(&sparseHandle) == kD3D_OK && sparseHandle != 0u);
        EXPECT(!sb.IsRecording());

        // Apply sparse block: recorded items update, unrecorded ZWRITEENABLE remains untouched!
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_ZWRITEENABLE, FALSE) == kD3D_OK);
        EXPECT(sb.ApplyStateBlock(sparseHandle, live) == kD3D_OK);
        EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_ALPHABLENDENABLE, &val) == kD3D_OK && val == TRUE);
        EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_SRCBLEND, &val) == kD3D_OK && val == kD3DBLEND_SRCALPHA);
        EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_ZWRITEENABLE, &val) == kD3D_OK && val == FALSE);
        EXPECT(GetLiveTextureStageState(live, 0u, kD3DTSS_ADDRESSU, &val) == kD3D_OK && val == kD3DTADDRESS_MIRROR);
        EXPECT(GetLiveTextureStageState(live, 0u, kD3DTSS_ADDRESSV, &val) == kD3D_OK && val == kD3DTADDRESS_MIRROR);
        EXPECT(live.textures[0] == texC);

        // CaptureStateBlock snapshots ONLY recorded items from live state (including new texture texB).
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);
        EXPECT(SetLiveTexture(live, 0u, texB) == kD3D_OK);
        EXPECT(sb.CaptureStateBlock(sparseHandle, live) == kD3D_OK);

        // Mutate live state again, then re-apply captured sparse block.
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_ALPHABLENDENABLE, TRUE) == kD3D_OK);
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_ZWRITEENABLE, FALSE) == kD3D_OK);
        EXPECT(SetLiveTexture(live, 0u, texA) == kD3D_OK);
        EXPECT(sb.ApplyStateBlock(sparseHandle, live) == kD3D_OK);
        EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_ALPHABLENDENABLE, &val) == kD3D_OK && val == FALSE);
        EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_ZWRITEENABLE, &val) == kD3D_OK && val == FALSE);
        EXPECT(live.textures[0] == texB);

        // CreateStateBlock: PIXELSTATE vs VERTEXSTATE vs ALL.
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_ALPHABLENDENABLE, TRUE) == kD3D_OK);
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE) == kD3D_OK);
        EXPECT(SetLiveTextureStageState(live, 0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
        EXPECT(SetLiveTextureStageState(live, 0u, kD3DTSS_TEXCOORDINDEX, 1u) == kD3D_OK);
        EXPECT(SetLiveTexture(live, 0u, texA) == kD3D_OK);
        EXPECT(SetLiveTexture(live, 1u, texC) == kD3D_OK);

        DWORD hAll = 0u, hPixel = 0u, hVertex = 0u;
        EXPECT(sb.CreateStateBlock(kD3DSBT_ALL, live, &hAll) == kD3D_OK && hAll != 0u);
        EXPECT(sb.CreateStateBlock(kD3DSBT_PIXELSTATE, live, &hPixel) == kD3D_OK && hPixel != 0u);
        EXPECT(sb.CreateStateBlock(kD3DSBT_VERTEXSTATE, live, &hVertex) == kD3D_OK && hVertex != 0u);

        // Flip everything in live state.
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_LIGHTING, TRUE) == kD3D_OK);
        EXPECT(SetLiveRenderState(live, kD3DRENDERSTATE_CULLMODE, kD3DCULL_CCW) == kD3D_OK);
        EXPECT(SetLiveTextureStageState(live, 0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE) == kD3D_OK);
        EXPECT(SetLiveTextureStageState(live, 0u, kD3DTSS_TEXCOORDINDEX, 0u) == kD3D_OK);
        EXPECT(SetLiveTexture(live, 0u, nullptr) == kD3D_OK);
        EXPECT(SetLiveTexture(live, 1u, nullptr) == kD3D_OK);

        // Apply PIXELSTATE: restores ALPHABLENDENABLE & COLOROP, leaves LIGHTING/CULLMODE/TEXCOORDINDEX/textures intact.
        EXPECT(sb.ApplyStateBlock(hPixel, live) == kD3D_OK);
        EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_ALPHABLENDENABLE, &val) == kD3D_OK && val == TRUE);
        EXPECT(GetLiveTextureStageState(live, 0u, kD3DTSS_COLOROP, &val) == kD3D_OK && val == kD3DTOP_SELECTARG1);
        EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_LIGHTING, &val) == kD3D_OK && val == TRUE);
        EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_CULLMODE, &val) == kD3D_OK && val == kD3DCULL_CCW);
        EXPECT(GetLiveTextureStageState(live, 0u, kD3DTSS_TEXCOORDINDEX, &val) == kD3D_OK && val == 0u);
        EXPECT(live.textures[0] == nullptr);

        // Apply VERTEXSTATE: restores LIGHTING/CULLMODE/TEXCOORDINDEX without touching textures.
        EXPECT(sb.ApplyStateBlock(hVertex, live) == kD3D_OK);
        EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_LIGHTING, &val) == kD3D_OK && val == FALSE);
        EXPECT(GetLiveRenderState(live, kD3DRENDERSTATE_CULLMODE, &val) == kD3D_OK && val == kD3DCULL_NONE);
        EXPECT(GetLiveTextureStageState(live, 0u, kD3DTSS_TEXCOORDINDEX, &val) == kD3D_OK && val == 1u);
        EXPECT(live.textures[0] == nullptr);

        // Apply ALL: restores textures too.
        EXPECT(sb.ApplyStateBlock(hAll, live) == kD3D_OK);
        EXPECT(live.textures[0] == texA && live.textures[1] == texC);

        // DeleteStateBlock releases refs; double-delete fails with INVALIDSTATEBLOCK.
        EXPECT(sb.DeleteStateBlock(sparseHandle) == kD3D_OK);
        EXPECT(sb.DeleteStateBlock(sparseHandle) == kD3DERR_INVALIDSTATEBLOCK);
        EXPECT(sb.DeleteStateBlock(hPixel) == kD3D_OK);
        EXPECT(sb.DeleteStateBlock(hVertex) == kD3D_OK);
        EXPECT(sb.DeleteStateBlock(hAll) == kD3D_OK);
        EXPECT(sb.GetBlockCount() == 0u);

        // Mid-recording teardown must release any textures captured in recordingBlock_.
        EXPECT(sb.BeginStateBlock() == kD3D_OK);
        EXPECT(DispatchSetTexture(live, sb, 0u, texA) == kD3D_OK);
        sb.Reset();
        EXPECT(!sb.IsRecording());
    }

    ReleaseLiveTextures(live);
    if (texC) texC->Release();
    if (texB) texB->Release();
    if (texA) texA->Release();
    dd7->Release();

    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
}

void TestFvfNormalizationAll11Observed() {
    using namespace bw::dx7;

    // Verify embedded FFP HLSL contains zero em dashes.
    EXPECT(!ContainsEmDash(std::string(kFfpHlslSource)));

    const D3DVIEWPORT7 vp{0u, 0u, 800u, 600u, 0.0f, 1.0f};
    std::vector<NormalizedFfpVertex> out;

    // Invalid FVF must fail cleanly.
    uint32_t dummyData[16]{};
    EXPECT(!NormalizeFfpVertices(0u, dummyData, 1u, vp, out));

    // All 11 observed FVFs from soa.exe with exact expected strides.
    struct ObservedFvfCase {
        DWORD fvf;
        uint32_t stride;
    };
    static constexpr ObservedFvfCase kCases[] = {
        {0x002u, 12u},
        {0x042u, 16u},
        {0x044u, 20u},
        {0x052u, 28u},
        {0x084u, 20u},
        {0x112u, 32u},
        {0x142u, 24u},
        {0x144u, 28u},
        {0x1C4u, 32u},
        {0x252u, 44u},
        {0x2C4u, 40u},
    };

    for (const auto& c : kCases) {
        const FvfLayout layout = DescribeFvf(c.fvf);
        EXPECT(layout.valid && layout.stride == c.stride);

        std::vector<uint8_t> buf(layout.stride, 0u);
        if (layout.isTransformed) {
            // Screen center with D3D7 -0.5 half-pixel adjustment: (-0.5, -0.5) -> NDC (-1, +1),
            // and rhw = 0.25 -> w = 4.0 for perspective-correct clip coordinates.
            const float sx = -0.5f;
            const float sy = -0.5f;
            const float sz = 0.25f;
            const float rhw = 0.25f;
            std::memcpy(buf.data() + layout.positionOffset + 0u, &sx, 4u);
            std::memcpy(buf.data() + layout.positionOffset + 4u, &sy, 4u);
            std::memcpy(buf.data() + layout.positionOffset + 8u, &sz, 4u);
            std::memcpy(buf.data() + layout.positionOffset + 12u, &rhw, 4u);
        } else {
            const float x = 1.5f, y = 2.5f, z = 3.5f;
            std::memcpy(buf.data() + layout.positionOffset + 0u, &x, 4u);
            std::memcpy(buf.data() + layout.positionOffset + 4u, &y, 4u);
            std::memcpy(buf.data() + layout.positionOffset + 8u, &z, 4u);
        }

        if (layout.hasNormal) {
            const float nx = 0.0f, ny = 1.0f, nz = 0.0f;
            std::memcpy(buf.data() + layout.normalOffset + 0u, &nx, 4u);
            std::memcpy(buf.data() + layout.normalOffset + 4u, &ny, 4u);
            std::memcpy(buf.data() + layout.normalOffset + 8u, &nz, 4u);
        }
        if (layout.hasDiffuse) {
            // D3DCOLOR ARGB = 0x80102030 (BGRA in memory: 30, 20, 10, 80)
            const DWORD diff = 0x80102030u;
            std::memcpy(buf.data() + layout.diffuseOffset, &diff, 4u);
        }
        if (layout.hasSpecular) {
            const DWORD spec = 0x40AABBCCu;
            std::memcpy(buf.data() + layout.specularOffset, &spec, 4u);
        }
        if (layout.texCoordCount >= 1u) {
            const float u0 = 0.25f, v0 = 0.75f;
            std::memcpy(buf.data() + layout.texCoordOffset[0] + 0u, &u0, 4u);
            std::memcpy(buf.data() + layout.texCoordOffset[0] + 4u, &v0, 4u);
        }
        if (layout.texCoordCount >= 2u) {
            const float u1 = 0.6f, v1 = 0.4f;
            std::memcpy(buf.data() + layout.texCoordOffset[1] + 0u, &u1, 4u);
            std::memcpy(buf.data() + layout.texCoordOffset[1] + 4u, &v1, 4u);
        }

        EXPECT(NormalizeFfpVertices(c.fvf, buf.data(), 1u, vp, out, 0.5f));
        EXPECT(out.size() == 1u);
        const NormalizedFfpVertex& v = out[0];

        if (layout.isTransformed) {
            // w = 4.0, ndcX = -1.0, ndcY = +1.0, ndcZ = 0.25 => clip = (-4, +4, +1, 4)
            EXPECT(std::fabs(v.pos[0] - (-4.0f)) < 1e-4f);
            EXPECT(std::fabs(v.pos[1] - 4.0f) < 1e-4f);
            EXPECT(std::fabs(v.pos[2] - 1.0f) < 1e-4f);
            EXPECT(std::fabs(v.pos[3] - 4.0f) < 1e-4f);
        } else {
            EXPECT(std::fabs(v.pos[0] - 1.5f) < 1e-4f);
            EXPECT(std::fabs(v.pos[1] - 2.5f) < 1e-4f);
            EXPECT(std::fabs(v.pos[2] - 3.5f) < 1e-4f);
            EXPECT(std::fabs(v.pos[3] - 1.0f) < 1e-4f);
            EXPECT(std::fabs(v.worldPos[0] - 1.5f) < 1e-4f);
        }

        if (layout.hasNormal) {
            EXPECT(std::fabs(v.worldNormal[1] - 1.0f) < 1e-4f);
        } else {
            EXPECT(std::fabs(v.worldNormal[0]) < 1e-5f && std::fabs(v.worldNormal[1]) < 1e-5f && std::fabs(v.worldNormal[2]) < 1e-5f);
        }

        if (layout.hasDiffuse) {
            EXPECT(std::fabs(v.diffuse[0] - (0x10 / 255.0f)) < 1e-4f);
            EXPECT(std::fabs(v.diffuse[1] - (0x20 / 255.0f)) < 1e-4f);
            EXPECT(std::fabs(v.diffuse[2] - (0x30 / 255.0f)) < 1e-4f);
            EXPECT(std::fabs(v.diffuse[3] - (0x80 / 255.0f)) < 1e-4f);
        } else {
            EXPECT(std::fabs(v.diffuse[0] - 1.0f) < 1e-4f && std::fabs(v.diffuse[3] - 1.0f) < 1e-4f);
        }

        if (layout.hasSpecular) {
            EXPECT(std::fabs(v.specular[0] - (0xAA / 255.0f)) < 1e-4f);
            EXPECT(std::fabs(v.specular[1] - (0xBB / 255.0f)) < 1e-4f);
            EXPECT(std::fabs(v.specular[2] - (0xCC / 255.0f)) < 1e-4f);
            EXPECT(std::fabs(v.specular[3] - (0x40 / 255.0f)) < 1e-4f);
        } else {
            EXPECT(std::fabs(v.specular[0]) < 1e-5f && std::fabs(v.specular[3] - 1.0f) < 1e-4f);
        }

        if (layout.texCoordCount >= 1u) {
            EXPECT(std::fabs(v.uv0[0] - 0.25f) < 1e-4f && std::fabs(v.uv0[1] - 0.75f) < 1e-4f);
        }
        if (layout.texCoordCount >= 2u) {
            EXPECT(std::fabs(v.uv1[0] - 0.6f) < 1e-4f && std::fabs(v.uv1[1] - 0.4f) < 1e-4f);
        }
    }
}

void TestD3D11StateCacheAndSamplerDescriptors() {
    using namespace bw::dx7;

    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    // 1. Verify DX7 sampler descriptor mapping (mip NONE -> MaxLOD=0, linear+mip -> 16x Aniso).
    FfpState state = MakeDefaultFfpState();
    {
        // Default: POINT / POINT / MIP_NONE -> MaxLOD == 0.0f, no anisotropy.
        const SamplerStateKey kPt = BuildSamplerStateKey(state.stages[0], 16u);
        const D3D11_SAMPLER_DESC dPt = BuildD3D11SamplerDesc(kPt);
        EXPECT(dPt.Filter == D3D11_FILTER_MIN_MAG_MIP_POINT);
        EXPECT(dPt.MaxAnisotropy == 1u);
        EXPECT(dPt.MaxLOD == 0.0f);

        // Linear min+mag + linear mip + default 16x config -> ANISOTROPIC 16x.
        SetLiveTextureStageState(state, 0u, kD3DTSS_MAGFILTER, kD3DTFG_LINEAR);
        SetLiveTextureStageState(state, 0u, kD3DTSS_MINFILTER, kD3DTFN_LINEAR);
        SetLiveTextureStageState(state, 0u, kD3DTSS_MIPFILTER, kD3DTFP_LINEAR);
        const SamplerStateKey kAniso = BuildSamplerStateKey(state.stages[0], 16u);
        const D3D11_SAMPLER_DESC dAniso = BuildD3D11SamplerDesc(kAniso);
        EXPECT(dAniso.Filter == D3D11_FILTER_ANISOTROPIC);
        EXPECT(dAniso.MaxAnisotropy == 16u);
        EXPECT(dAniso.MaxLOD == D3D11_FLOAT32_MAX);

        // With config anisotropy == 1 -> standard trilinear (no ANISOTROPIC).
        const SamplerStateKey kTri = BuildSamplerStateKey(state.stages[0], 1u);
        const D3D11_SAMPLER_DESC dTri = BuildD3D11SamplerDesc(kTri);
        EXPECT(dTri.Filter == D3D11_FILTER_MIN_MAG_MIP_LINEAR);
        EXPECT(dTri.MaxAnisotropy == 1u);

        // Explicit D3DTFN_ANISOTROPIC with MIP_NONE still uses ANISOTROPIC and clamps MaxLOD=0.
        SetLiveTextureStageState(state, 0u, kD3DTSS_MINFILTER, kD3DTFN_ANISOTROPIC);
        SetLiveTextureStageState(state, 0u, kD3DTSS_MIPFILTER, kD3DTFP_NONE);
        const SamplerStateKey kAnisoNoMip = BuildSamplerStateKey(state.stages[0], 8u);
        const D3D11_SAMPLER_DESC dAnisoNoMip = BuildD3D11SamplerDesc(kAnisoNoMip);
        EXPECT(dAnisoNoMip.Filter == D3D11_FILTER_ANISOTROPIC);
        EXPECT(dAnisoNoMip.MaxAnisotropy == 8u);
        EXPECT(dAnisoNoMip.MaxLOD == 0.0f);
    }

    // 2. Verify D3D11 blend descriptor maps *_COLOR to *_ALPHA for alpha channel blend factors.
    SetLiveRenderState(state, kD3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
    SetLiveRenderState(state, kD3DRENDERSTATE_SRCBLEND, kD3DBLEND_DESTCOLOR);
    SetLiveRenderState(state, kD3DRENDERSTATE_DESTBLEND, kD3DBLEND_SRCCOLOR);
    const BlendStateKey colorBlendKey = BuildBlendStateKey(state);
    const D3D11_BLEND_DESC colorBlendDesc = BuildD3D11BlendDesc(colorBlendKey);
    EXPECT(colorBlendDesc.RenderTarget[0].SrcBlend == D3D11_BLEND_DEST_COLOR);
    EXPECT(colorBlendDesc.RenderTarget[0].DestBlend == D3D11_BLEND_SRC_COLOR);
    EXPECT(colorBlendDesc.RenderTarget[0].SrcBlendAlpha == D3D11_BLEND_DEST_ALPHA);
    EXPECT(colorBlendDesc.RenderTarget[0].DestBlendAlpha == D3D11_BLEND_SRC_ALPHA);

    // 3. WARP cache deduplication & clean reset across device recreation.
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    D3D11Backend backend;
    EXPECT(backend.Initialize(opts));
    if (backend.IsInitialized()) {
        ID3D11Device* dev1 = backend.GetDevice();
        D3D11StateCache& cache = backend.GetStateCache();

        ID3D11BlendState* bs1 = cache.GetBlendState(dev1, colorBlendKey);
        ID3D11BlendState* bs2 = cache.GetBlendState(dev1, colorBlendKey);
        EXPECT(bs1 != nullptr && bs1 == bs2);

        const DepthStencilStateKey dssKey = BuildDepthStencilStateKey(state, true);
        ID3D11DepthStencilState* dss1 = cache.GetDepthStencilState(dev1, dssKey);
        ID3D11DepthStencilState* dss2 = cache.GetDepthStencilState(dev1, dssKey);
        EXPECT(dss1 != nullptr && dss1 == dss2);

        const RasterizerStateKey rsKey = BuildRasterizerStateKey(state, false);
        ID3D11RasterizerState* rs1 = cache.GetRasterizerState(dev1, rsKey);
        ID3D11RasterizerState* rs2 = cache.GetRasterizerState(dev1, rsKey);
        EXPECT(rs1 != nullptr && rs1 == rs2);

        const SamplerStateKey sKey = BuildSamplerStateKey(state.stages[0], 16u);
        ID3D11SamplerState* samp1 = cache.GetSamplerState(dev1, sKey);
        ID3D11SamplerState* samp2 = cache.GetSamplerState(dev1, sKey);
        EXPECT(samp1 != nullptr && samp1 == samp2);

        const D3D11StateCacheStats st = cache.GetStats();
        EXPECT(st.blendCount == 1u && st.depthStencilCount == 1u && st.rasterizerCount == 1u && st.samplerCount == 1u);
        EXPECT(st.misses == 4u && st.hits == 4u);

        // Recreate D3D11 device: cache must reset cleanly with zero device ref leaks.
        backend.Shutdown();
        EXPECT(backend.GetLastShutdownDeviceRefCount() == 0u);
        EXPECT(cache.GetStats().blendCount == 0u);
        EXPECT(cache.GetStats().samplerCount == 0u);
        EXPECT(cache.GetStats().resets >= 1u);

        EXPECT(backend.Initialize(opts));
        ID3D11BlendState* bsRecreated = cache.GetBlendState(backend.GetDevice(), colorBlendKey);
        EXPECT(bsRecreated != nullptr);
        backend.Shutdown();
        EXPECT(backend.GetLastShutdownDeviceRefCount() == 0u);
    }

    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

void TestD3D11WarpFfpShadersRingsAndRendering() {
    using namespace bw::dx7;

    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    D3D11Backend backend;
    EXPECT(backend.Initialize(opts));
    if (!backend.IsInitialized()) return;

    EXPECT(backend.AreFfpShadersReady());
    EXPECT(backend.GetFfpVertexShader() != nullptr);
    EXPECT(backend.GetFfpPixelShader() != nullptr);
    EXPECT(backend.GetFfpInputLayout() != nullptr);
    EXPECT(backend.GetFfpVsConstantBuffer() != nullptr);
    EXPECT(backend.GetFfpPsConstantBuffer() != nullptr);
    // Internal FFP pipeline resources must NOT touch g_liveGpuResourceCount.
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);

    // 1. Dynamic vertex/index ring upload buffer behavior (DISCARD, NO_OVERWRITE, wrap, grow).
    {
        std::vector<uint8_t> smallData(256u, 0x5Au);
        ID3D11Buffer* buf1 = nullptr;
        ID3D11Buffer* buf2 = nullptr;
        uint32_t off1 = 999u, off2 = 0u;
        EXPECT(backend.UploadDynamicVertices(smallData.data(), 256u, 88u, buf1, off1));
        EXPECT(buf1 != nullptr && off1 == 0u);
        EXPECT(backend.GetVertexRingStats().discards == 1u);
        EXPECT(backend.GetVertexRingStats().noOverwrites == 0u);

        EXPECT(backend.UploadDynamicVertices(smallData.data(), 256u, 88u, buf2, off2));
        EXPECT(buf2 == buf1 && off2 == 264u); // 256 aligned up to multiple of 88 = 264
        EXPECT(backend.GetVertexRingStats().noOverwrites == 1u);

        // Force wrap on index ring (initial capacity 1 MB -> upload 600 KB twice).
        std::vector<uint8_t> chunk600k(600u * 1024u, 0x11u);
        ID3D11Buffer* ib1 = nullptr;
        ID3D11Buffer* ib2 = nullptr;
        uint32_t ibOff1 = 1u, ibOff2 = 1u;
        EXPECT(backend.UploadDynamicIndices(chunk600k.data(), static_cast<uint32_t>(chunk600k.size()), 2u, ib1, ibOff1));
        EXPECT(ib1 != nullptr && ibOff1 == 0u);
        EXPECT(backend.UploadDynamicIndices(chunk600k.data(), static_cast<uint32_t>(chunk600k.size()), 2u, ib2, ibOff2));
        EXPECT(ib2 == ib1 && ibOff2 == 0u); // Wrapped cleanly with DISCARD
        EXPECT(backend.GetIndexRingStats().discards == 2u);

        // Force growth on index ring (1.5 MB > 1 MB capacity).
        std::vector<uint8_t> chunk1500k(1536u * 1024u, 0x22u);
        ID3D11Buffer* ibGrown = nullptr;
        uint32_t ibGrownOff = 1u;
        EXPECT(backend.UploadDynamicIndices(chunk1500k.data(), static_cast<uint32_t>(chunk1500k.size()), 2u, ibGrown, ibGrownOff));
        EXPECT(ibGrown != nullptr && ibGrownOff == 0u);
        EXPECT(backend.GetIndexRingStats().grows >= 1u);
        EXPECT(backend.GetIndexRingStats().capacity >= chunk1500k.size());
    }

    // Helper to create a 64x64 RGBA8 RTT + solid 4x4 RGBA8 textures directly on WARP device.
    ID3D11Device* dev = backend.GetDevice();
    ID3D11DeviceContext* ctx = backend.GetContext();

    constexpr uint32_t kRtW = 64u;
    constexpr uint32_t kRtH = 64u;
    ID3D11Texture2D* rtTex = nullptr;
    ID3D11RenderTargetView* rtRtv = nullptr;
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kRtW;
        td.Height = kRtH;
        td.MipLevels = 1u;
        td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        EXPECT(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &rtTex)));
        if (rtTex) {
            EXPECT(SUCCEEDED(dev->CreateRenderTargetView(rtTex, nullptr, &rtRtv)));
        }
    }

    auto createSolidSrv = [&](uint8_t r, uint8_t g, uint8_t b, uint8_t a, ID3D11Texture2D*& outTex, ID3D11ShaderResourceView*& outSrv) {
        outTex = nullptr;
        outSrv = nullptr;
        uint8_t pixels[4 * 4 * 4];
        for (size_t i = 0; i < 16; ++i) {
            pixels[i * 4 + 0] = r;
            pixels[i * 4 + 1] = g;
            pixels[i * 4 + 2] = b;
            pixels[i * 4 + 3] = a;
        }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 4u;
        td.Height = 4u;
        td.MipLevels = 1u;
        td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{pixels, 4u * 4u, 0u};
        if (SUCCEEDED(dev->CreateTexture2D(&td, &init, &outTex)) && outTex) {
            dev->CreateShaderResourceView(outTex, nullptr, &outSrv);
        }
        return outTex != nullptr && outSrv != nullptr;
    };

    ID3D11Texture2D* texBase = nullptr;
    ID3D11ShaderResourceView* srvBase = nullptr;
    ID3D11Texture2D* texNeutral = nullptr;
    ID3D11ShaderResourceView* srvNeutral = nullptr;
    ID3D11Texture2D* texDark = nullptr;
    ID3D11ShaderResourceView* srvDark = nullptr;
    EXPECT(createSolidSrv(128u, 255u, 255u, 255u, texBase, srvBase));
    EXPECT(createSolidSrv(128u, 128u, 128u, 255u, texNeutral, srvNeutral));
    EXPECT(createSolidSrv(64u, 64u, 64u, 255u, texDark, srvDark));

    if (rtTex && rtRtv && srvBase && srvNeutral && srvDark) {
        const uint16_t quadIdx[6] = {0u, 1u, 2u, 0u, 2u, 3u};

        auto readCenterPixel = [&](uint8_t outRgba[4]) {
            std::vector<uint8_t> rb;
            uint32_t rw = 0u, rh = 0u;
            if (!backend.ReadbackTexture2D(rtTex, 0u, rb, rw, rh) || rw != kRtW || rh != kRtH) {
                return false;
            }
            const size_t idx = (32u * rw + 32u) * 4u;
            std::memcpy(outRgba, &rb[idx], 4u);
            return true;
        };

        // 2. Transformed XYZRHW (0x144) + Stage 0 MODULATE + Stage 1 MODULATE2X (neutral & dark).
        {
            struct V144 { float x, y, z, rhw; DWORD diff; float u, v; };
            static_assert(sizeof(V144) == 28);
            // Diffuse: R=255, G=128, B=64, A=255 -> 0xFFFF8040
            const DWORD diff = 0xFFFF8040u;
            const V144 quad[4] = {
                {-0.5f,          -0.5f,          0.5f, 1.0f, diff, 0.0f, 0.0f},
                {kRtW - 0.5f,    -0.5f,          0.5f, 1.0f, diff, 1.0f, 0.0f},
                {kRtW - 0.5f,    kRtH - 0.5f,    0.5f, 1.0f, diff, 1.0f, 1.0f},
                {-0.5f,          kRtH - 0.5f,    0.5f, 1.0f, diff, 0.0f, 1.0f},
            };

            FfpState st = MakeDefaultFfpState(kRtW, kRtH, false);
            SetLiveRenderState(st, kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            SetLiveRenderState(st, kD3DRENDERSTATE_LIGHTING, FALSE);
            SetLiveTextureStageState(st, 0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE);
            SetLiveTextureStageState(st, 0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE);
            SetLiveTextureStageState(st, 0u, kD3DTSS_COLORARG2, kD3DTA_DIFFUSE);
            SetLiveTextureStageState(st, 1u, kD3DTSS_COLOROP, kD3DTOP_MODULATE2X);
            SetLiveTextureStageState(st, 1u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE);
            SetLiveTextureStageState(st, 1u, kD3DTSS_COLORARG2, kD3DTA_CURRENT);
            SetLiveTextureStageState(st, 1u, kD3DTSS_TEXCOORDINDEX, 0u);

            std::vector<NormalizedFfpVertex> norm;
            EXPECT(NormalizeFfpVertices(0x144u, quad, 4u, st.viewport, norm, 0.5f));

            const float clearBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            ctx->ClearRenderTargetView(rtRtv, clearBlack);
            EXPECT(backend.DrawFfpPrimitives(
                st, 0x144u, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                norm.data(), 4u, quadIdx, 6u, rtRtv, nullptr, srvBase, srvNeutral
            ));
            uint8_t px[4]{};
            EXPECT(readCenterPixel(px));
            // Stage 0: (128/255 * 1.0, 1.0 * 128/255, 1.0 * 64/255) = (128, 128, 64); Stage 1: * (128/255 * 2) ~= 1.004
            EXPECT(PixelNear(px, 128u, 128u, 64u, 255u, 4u));

            // Now with dark Stage 1 (64/255 * 2 ~= 0.502) -> ~(64, 64, 32).
            ctx->ClearRenderTargetView(rtRtv, clearBlack);
            EXPECT(backend.DrawFfpPrimitives(
                st, 0x144u, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                norm.data(), 4u, quadIdx, 6u, rtRtv, nullptr, srvBase, srvDark
            ));
            EXPECT(readCenterPixel(px));
            EXPECT(PixelNear(px, 64u, 64u, 32u, 255u, 4u));
        }

        // 3. Untransformed XYZ (0x112) + World/View/Proj + Directional Sun Light + Ambient + Material.
        {
            struct V112 { float x, y, z, nx, ny, nz, u, v; };
            static_assert(sizeof(V112) == 32);
            // Local quad centered at (-2, 0, 0) shifted by WORLD(+2, 0, 0) into NDC [-1..+1].
            const V112 quad[4] = {
                {-3.0f,  1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f},
                {-1.0f,  1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 1.0f, 0.0f},
                {-1.0f, -1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 1.0f, 1.0f},
                {-3.0f, -1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f},
            };

            FfpState st = MakeDefaultFfpState(kRtW, kRtH, false);
            D3DMATRIX world = MakeIdentityD3DMatrix();
            world.m[3][0] = 2.0f;
            SetLiveTransform(st, kD3DTRANSFORMSTATE_WORLD, world);
            SetLiveRenderState(st, kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            SetLiveRenderState(st, kD3DRENDERSTATE_LIGHTING, TRUE);
            SetLiveRenderState(st, kD3DRENDERSTATE_AMBIENT, 0xFF333333u); // ~0.2, 0.2, 0.2
            SetLiveTextureStageState(st, 0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

            D3DMATERIAL7 mat{};
            mat.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
            mat.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
            SetLiveMaterial(st, mat);

            D3DLIGHT7 sun{};
            sun.dltType = kD3DLIGHT_DIRECTIONAL;
            sun.dcvDiffuse = {0.5f, 0.25f, 0.0f, 1.0f};
            sun.dvDirection = {0.0f, 0.0f, 1.0f}; // Travels +Z, so L = -dir = (0,0,-1) -> NdotL = 1.0
            SetLiveLight(st, 0u, sun);
            SetLiveLightEnable(st, 0u, TRUE);

            std::vector<NormalizedFfpVertex> norm;
            EXPECT(NormalizeFfpVertices(0x112u, quad, 4u, st.viewport, norm));

            const float clearBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            ctx->ClearRenderTargetView(rtRtv, clearBlack);
            EXPECT(backend.DrawFfpPrimitives(
                st, 0x112u, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                norm.data(), 4u, quadIdx, 6u, rtRtv, nullptr
            ));
            uint8_t px[4]{};
            EXPECT(readCenterPixel(px));
            // Expected RGB = (0.2 + 0.5, 0.2 + 0.25, 0.2 + 0.0) = (179, 115, 51)
            EXPECT(PixelNear(px, 179u, 115u, 51u, 255u, 4u));
        }

        // 4. ALPHATESTENABLE / ALPHAREF / ALPHAFUNC across all 8 D3DCMP_* functions.
        {
            struct V044 { float x, y, z, rhw; DWORD diff; };
            static_assert(sizeof(V044) == 20);
            // Green with alpha = 128 (0x80)
            const DWORD greenHalf = 0x8000FF00u;
            const V044 quad[4] = {
                {-0.5f,          -0.5f,          0.5f, 1.0f, greenHalf},
                {kRtW - 0.5f,    -0.5f,          0.5f, 1.0f, greenHalf},
                {kRtW - 0.5f,    kRtH - 0.5f,    0.5f, 1.0f, greenHalf},
                {-0.5f,          kRtH - 0.5f,    0.5f, 1.0f, greenHalf},
            };

            FfpState st = MakeDefaultFfpState(kRtW, kRtH, false);
            SetLiveRenderState(st, kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            SetLiveRenderState(st, kD3DRENDERSTATE_ALPHATESTENABLE, TRUE);
            SetLiveRenderState(st, kD3DRENDERSTATE_ALPHAREF, 128u);
            SetLiveTextureStageState(st, 0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

            std::vector<NormalizedFfpVertex> norm;
            EXPECT(NormalizeFfpVertices(0x044u, quad, 4u, st.viewport, norm, 0.5f));

            struct AlphaCmpExpect {
                DWORD func;
                bool expectPass;
            };
            static constexpr AlphaCmpExpect kAlphaCases[8] = {
                {kD3DCMP_NEVER,        false},
                {kD3DCMP_LESS,         false},
                {kD3DCMP_EQUAL,        true},
                {kD3DCMP_LESSEQUAL,    true},
                {kD3DCMP_GREATER,      false},
                {kD3DCMP_NOTEQUAL,     false},
                {kD3DCMP_GREATEREQUAL, true},
                {kD3DCMP_ALWAYS,       true},
            };

            const float clearMagenta[4] = {1.0f, 0.0f, 1.0f, 1.0f};
            for (const auto& ac : kAlphaCases) {
                ctx->ClearRenderTargetView(rtRtv, clearMagenta);
                SetLiveRenderState(st, kD3DRENDERSTATE_ALPHAFUNC, ac.func);
                EXPECT(backend.DrawFfpPrimitives(
                    st, 0x044u, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                    norm.data(), 4u, quadIdx, 6u, rtRtv, nullptr
                ));
                uint8_t px[4]{};
                EXPECT(readCenterPixel(px));
                if (ac.expectPass) {
                    EXPECT(PixelNear(px, 0u, 255u, 0u, 128u, 3u));
                } else {
                    EXPECT(PixelNear(px, 255u, 0u, 255u, 255u, 3u));
                }
            }
        }

        // 5. Fog equations: EXP2, EXP, LINEAR (vertex/table), plus XYZRHW SPECULAR.a fog.
        {
            struct V042 { float x, y, z; DWORD diff; };
            static_assert(sizeof(V042) == 16);
            // Place quad at view z = 10.0; projection maps z=10 to ndcZ=0.5 (z' = 0.05*z).
            const V042 quad[4] = {
                {-1.0f,  1.0f, 10.0f, 0xFFFFFFFFu},
                { 1.0f,  1.0f, 10.0f, 0xFFFFFFFFu},
                { 1.0f, -1.0f, 10.0f, 0xFFFFFFFFu},
                {-1.0f, -1.0f, 10.0f, 0xFFFFFFFFu},
            };

            FfpState st = MakeDefaultFfpState(kRtW, kRtH, false);
            D3DMATRIX proj = MakeIdentityD3DMatrix();
            proj.m[2][2] = 0.05f; // z=10 -> ndcZ=0.5
            SetLiveTransform(st, kD3DTRANSFORMSTATE_PROJECTION, proj);
            SetLiveRenderState(st, kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            SetLiveRenderState(st, kD3DRENDERSTATE_LIGHTING, FALSE);
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGENABLE, TRUE);
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGCOLOR, 0xFF0000FFu); // Blue fog
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGDENSITY, FloatToDwordBits(0.1f));
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGSTART, FloatToDwordBits(0.0f));
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGEND, FloatToDwordBits(20.0f));
            SetLiveTextureStageState(st, 0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

            std::vector<NormalizedFfpVertex> norm;
            EXPECT(NormalizeFfpVertices(0x042u, quad, 4u, st.viewport, norm));

            const float clearBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            uint8_t px[4]{};

            // EXP2: fd = 0.1 * 10 = 1.0 -> exp(-1) = 0.3679 -> R=G=94, B=255.
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGVERTEXMODE, kD3DFOG_EXP2);
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGTABLEMODE, kD3DFOG_NONE);
            ctx->ClearRenderTargetView(rtRtv, clearBlack);
            EXPECT(backend.DrawFfpPrimitives(
                st, 0x042u, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                norm.data(), 4u, quadIdx, 6u, rtRtv, nullptr
            ));
            EXPECT(readCenterPixel(px));
            EXPECT(PixelNear(px, 94u, 94u, 255u, 255u, 4u));

            // EXP: density = 0.05, d = 10 -> exp(-0.5) = 0.6065 -> R=G=155, B=255.
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGVERTEXMODE, kD3DFOG_EXP);
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGDENSITY, FloatToDwordBits(0.05f));
            ctx->ClearRenderTargetView(rtRtv, clearBlack);
            EXPECT(backend.DrawFfpPrimitives(
                st, 0x042u, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                norm.data(), 4u, quadIdx, 6u, rtRtv, nullptr
            ));
            EXPECT(readCenterPixel(px));
            EXPECT(PixelNear(px, 155u, 155u, 255u, 255u, 4u));

            // Table LINEAR: start=0, end=20, d=10 -> f=0.5 -> R=G=128, B=255.
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGVERTEXMODE, kD3DFOG_NONE);
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGTABLEMODE, kD3DFOG_LINEAR);
            ctx->ClearRenderTargetView(rtRtv, clearBlack);
            EXPECT(backend.DrawFfpPrimitives(
                st, 0x042u, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                norm.data(), 4u, quadIdx, 6u, rtRtv, nullptr
            ));
            EXPECT(readCenterPixel(px));
            EXPECT(PixelNear(px, 128u, 128u, 255u, 255u, 4u));

            // Transformed XYZRHW (0x1C4) SPECULAR.a vertex fog (0x80 -> f ~= 0.502) toward RED fog.
            struct V1C4 { float x, y, z, rhw; DWORD diff; DWORD spec; float u, v; };
            static_assert(sizeof(V1C4) == 32);
            const V1C4 qFog[4] = {
                {-0.5f,       -0.5f,       0.5f, 1.0f, 0xFFFFFFFFu, 0x80000000u, 0.0f, 0.0f},
                {kRtW - 0.5f, -0.5f,       0.5f, 1.0f, 0xFFFFFFFFu, 0x80000000u, 1.0f, 0.0f},
                {kRtW - 0.5f, kRtH - 0.5f, 0.5f, 1.0f, 0xFFFFFFFFu, 0x80000000u, 1.0f, 1.0f},
                {-0.5f,       kRtH - 0.5f, 0.5f, 1.0f, 0xFFFFFFFFu, 0x80000000u, 0.0f, 1.0f},
            };
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGCOLOR, 0xFFFF0000u); // Red fog
            SetLiveRenderState(st, kD3DRENDERSTATE_FOGTABLEMODE, kD3DFOG_NONE);
            std::vector<NormalizedFfpVertex> normFog;
            EXPECT(NormalizeFfpVertices(0x1C4u, qFog, 4u, st.viewport, normFog, 0.5f));
            ctx->ClearRenderTargetView(rtRtv, clearBlack);
            EXPECT(backend.DrawFfpPrimitives(
                st, 0x1C4u, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                normFog.data(), 4u, quadIdx, 6u, rtRtv, nullptr
            ));
            EXPECT(readCenterPixel(px));
            EXPECT(PixelNear(px, 255u, 128u, 128u, 255u, 4u));
        }
    }

    if (srvDark) srvDark->Release();
    if (texDark) texDark->Release();
    if (srvNeutral) srvNeutral->Release();
    if (texNeutral) texNeutral->Release();
    if (srvBase) srvBase->Release();
    if (texBase) texBase->Release();
    if (rtRtv) rtRtv->Release();
    if (rtTex) rtTex->Release();

    backend.Shutdown();
    EXPECT(backend.GetLastShutdownDeviceRefCount() == 0u);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

// ---------------------------------------------------------------------------
// Slice 2 Task 3 (S2-06): IDirect3DDevice7 End-to-End WARP Rendering & RTT
// ---------------------------------------------------------------------------

void TestD3D7DeviceCoreClearAndEnumTextureFormats() {
    using namespace bw::dx7;

    const int64_t baselineDevs = Dx7Direct3DDevice::GetLiveDeviceCount();
    const int64_t baselineSurfs = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);

    IDirect3D7* d3d = nullptr;
    EXPECT(dd7->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

    constexpr uint32_t kW = 64u;
    constexpr uint32_t kH = 64u;

    DDSURFACEDESC2 rtDesc{};
    rtDesc.dwSize = sizeof(rtDesc);
    rtDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    rtDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE;
    rtDesc.dwWidth = kW;
    rtDesc.dwHeight = kH;
    rtDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* rtSurf = nullptr;
    EXPECT(dd7->CreateSurface(&rtDesc, &rtSurf, nullptr) == kDD_OK);

    DDSURFACEDESC2 zDesc{};
    zDesc.dwSize = sizeof(zDesc);
    zDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    zDesc.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY;
    zDesc.dwWidth = kW;
    zDesc.dwHeight = kH;
    zDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::Z24);
    IDirectDrawSurface7* zSurf = nullptr;
    EXPECT(dd7->CreateSurface(&zDesc, &zSurf, nullptr) == kDD_OK);

    if (rtSurf && zSurf) {
        EXPECT(rtSurf->AddAttachedSurface(zSurf) == kDD_OK);
    }

    IDirect3DDevice7* dev = nullptr;
    if (d3d && rtSurf) {
        EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, rtSurf, &dev) == kD3D_OK && dev != nullptr);
    }

    if (dev && rtSurf) {
        // 1. QueryInterface & refcount sanity.
        IUnknown* unk = nullptr;
        EXPECT(dev->QueryInterface(kIID_IUnknown, reinterpret_cast<void**>(&unk)) == kD3D_OK && unk != nullptr);
        if (unk) unk->Release();
        IDirect3DDevice7* devQi = nullptr;
        EXPECT(dev->QueryInterface(kIID_IDirect3DDevice7, reinterpret_cast<void**>(&devQi)) == kD3D_OK && devQi == dev);
        if (devQi) devQi->Release();
        void* badQi = nullptr;
        EXPECT(dev->QueryInterface(kIID_IDirectDraw7, &badQi) == kDDERR_NOINTERFACE && badQi == nullptr);

        // 2. EnumTextureFormats: all 6 required formats + cancel support.
        EXPECT(dev->EnumTextureFormats(nullptr, nullptr) == kDDERR_INVALIDPARAMS);
        struct TexFmtCap {
            std::vector<PixelFormat> fmts;
            int cancelAfter = 0;
        } tfCap{};
        auto enumTexCb = [](DDPIXELFORMAT* pf, LPVOID ctx) -> HRESULT {
            auto* c = static_cast<TexFmtCap*>(ctx);
            if (pf) c->fmts.push_back(IdentifyPixelFormat(*pf));
            if (c->cancelAfter > 0 && static_cast<int>(c->fmts.size()) >= c->cancelAfter) {
                return kD3DENUMRET_CANCEL;
            }
            return kD3DENUMRET_OK;
        };
        EXPECT(dev->EnumTextureFormats(enumTexCb, &tfCap) == kD3D_OK);
        EXPECT(tfCap.fmts.size() == 6u);
        if (tfCap.fmts.size() == 6u) {
            EXPECT(tfCap.fmts[0] == PixelFormat::R5G6B5);
            EXPECT(tfCap.fmts[1] == PixelFormat::X1R5G5B5);
            EXPECT(tfCap.fmts[2] == PixelFormat::A1R5G5B5);
            EXPECT(tfCap.fmts[3] == PixelFormat::A4R4G4B4);
            EXPECT(tfCap.fmts[4] == PixelFormat::X8R8G8B8);
            EXPECT(tfCap.fmts[5] == PixelFormat::A8R8G8B8);
        }
        TexFmtCap cancelCap{};
        cancelCap.cancelAfter = 2;
        EXPECT(dev->EnumTextureFormats(enumTexCb, &cancelCap) == kD3D_OK);
        EXPECT(cancelCap.fmts.size() == 2u);

        // 3. BeginScene / EndScene contract.
        EXPECT(dev->EndScene() == kD3DERR_NOTINBEGIN);
        EXPECT(dev->BeginScene() == kD3D_OK);
        EXPECT(dev->BeginScene() == kD3DERR_INBEGIN);
        EXPECT(dev->EndScene() == kD3D_OK);
        EXPECT(dev->EndScene() == kD3DERR_NOTINBEGIN);

        // 4. Clear outside BeginScene (soa.exe calls Clear at 0x624BAD before BeginScene):
        //    Verify exact TARGET vs ZBUFFER flags and sub-rect color & depth clears.
        D3D11Backend* backend = ddImpl->GetD3D11Backend();
        Dx7Surface* rtImpl = Dx7Surface::FromInterface(rtSurf);
        auto readPx = [&](uint32_t x, uint32_t y, uint8_t outRgba[4]) -> bool {
            std::vector<uint8_t> rb;
            uint32_t rw = 0u, rh = 0u;
            if (!backend || !backend->ReadbackTexture2D(rtImpl->GetGpuTexture(), 0u, rb, rw, rh)) return false;
            if (x >= rw || y >= rh) return false;
            std::memcpy(outRgba, &rb[(y * rw + x) * 4u], 4u);
            return true;
        };

        // Invalid Clear arguments.
        EXPECT(dev->Clear(1u, nullptr, kD3DCLEAR_TARGET, 0u, 1.0f, 0u) == kDDERR_INVALIDPARAMS);
        EXPECT(dev->Clear(0u, nullptr, 0u, 0u, 1.0f, 0u) == kDDERR_INVALIDPARAMS);

        // Full target clear to RED (0xFFFF0000) + Z = 0.2f outside BeginScene.
        EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFFFF0000u, 0.2f, 0u) == kD3D_OK);
        uint8_t px[4]{};
        EXPECT(readPx(8u, 8u, px) && PixelNear(px, 255u, 0u, 0u, 255u, 2u));
        EXPECT(readPx(48u, 48u, px) && PixelNear(px, 255u, 0u, 0u, 255u, 2u));

        // Full Z-only clear with non-zero MAGENTA dwColor must NOT touch color!
        EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_ZBUFFER, 0xFFFF00FFu, 0.2f, 0u) == kD3D_OK);
        EXPECT(readPx(8u, 8u, px) && PixelNear(px, 255u, 0u, 0u, 255u, 2u));

        // Sub-rect Z-only clear [32..64, 32..64] to Z = 1.0f with non-zero CYAN dwColor:
        // Color must remain RED everywhere; depth inside [32..64, 32..64] becomes 1.0f.
        D3DRECT zSubRect{32, 32, 64, 64};
        EXPECT(dev->Clear(1u, &zSubRect, kD3DCLEAR_ZBUFFER, 0xFF00FFFFu, 1.0f, 0u) == kD3D_OK);
        EXPECT(readPx(48u, 48u, px) && PixelNear(px, 255u, 0u, 0u, 255u, 2u));

        // Draw a fullscreen GREEN quad at z = 0.5f with ZENABLE = TRUE, ZFUNC = LESSEQUAL:
        // Only the sub-rect where Z was cleared to 1.0f should turn GREEN; outside stays RED!
        struct V044 { float x, y, z, rhw; DWORD diff; };
        const V044 fullGreen[4] = {
            {-0.5f,        -0.5f,        0.5f, 1.0f, 0xFF00FF00u},
            {kW - 0.5f,    -0.5f,        0.5f, 1.0f, 0xFF00FF00u},
            {kW - 0.5f,    kH - 0.5f,    0.5f, 1.0f, 0xFF00FF00u},
            {-0.5f,        kH - 0.5f,    0.5f, 1.0f, 0xFF00FF00u},
        };
        const WORD quadIdx[6] = {0u, 1u, 2u, 0u, 2u, 3u};

        EXPECT(dev->BeginScene() == kD3D_OK);
        EXPECT(dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE) == kD3D_OK);
        EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE) == kD3D_OK);
        EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZFUNC, kD3DCMP_LESSEQUAL) == kD3D_OK);
        EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
        EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x044u, const_cast<V044*>(fullGreen), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);

        // Sub-rect color-only clear [0..16, 0..16] to BLUE (0xFF0000FF) inside BeginScene.
        D3DRECT cSubRect{0, 0, 16, 16};
        EXPECT(dev->Clear(1u, &cSubRect, kD3DCLEAR_TARGET, 0xFF0000FFu, 0.9f, 0u) == kD3D_OK);
        EXPECT(dev->EndScene() == kD3D_OK);

        // Verify all 3 regions:
        // (8, 8) inside cSubRect -> BLUE
        EXPECT(readPx(8u, 8u, px) && PixelNear(px, 0u, 0u, 255u, 255u, 2u));
        // (24, 24) outside both sub-rects -> stayed RED (blocked by Z = 0.2f)
        EXPECT(readPx(24u, 24u, px) && PixelNear(px, 255u, 0u, 0u, 255u, 2u));
        // (48, 48) inside zSubRect -> turned GREEN (passed Z = 1.0f)
        EXPECT(readPx(48u, 48u, px) && PixelNear(px, 0u, 255u, 0u, 255u, 2u));

        EXPECT(dev->Release() == 0u);
    }

    if (zSurf) zSurf->Release();
    if (rtSurf) rtSurf->Release();
    if (d3d) d3d->Release();
    dd7->Release();

    EXPECT(Dx7Direct3DDevice::GetLiveDeviceCount() == baselineDevs);
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurfs);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

void TestD3D7DeviceWarpEndToEndRendering() {
    using namespace bw::dx7;

    const int64_t baselineDevs = Dx7Direct3DDevice::GetLiveDeviceCount();
    const int64_t baselineSurfs = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineVbs = Dx7VertexBuffer::GetLiveVertexBufferCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);

    IDirect3D7* d3d = nullptr;
    EXPECT(dd7->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

    auto createSurface = [&](DWORD w, DWORD h, DWORD caps, PixelFormat fmt) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 d{};
        d.dwSize = sizeof(d);
        d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        d.ddsCaps.dwCaps = caps;
        d.dwWidth = w;
        d.dwHeight = h;
        d.ddpfPixelFormat = MakePixelFormat(fmt);
        IDirectDrawSurface7* s = nullptr;
        EXPECT(dd7->CreateSurface(&d, &s, nullptr) == kDD_OK);
        return s;
    };

    auto fillSolidArgb32 = [](IDirectDrawSurface7* surf, uint32_t argb) -> bool {
        DDSURFACEDESC2 ld{};
        ld.dwSize = sizeof(ld);
        if (surf->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) != kDD_OK) return false;
        for (DWORD y = 0u; y < ld.dwHeight; ++y) {
            auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
            for (DWORD x = 0u; x < ld.dwWidth; ++x) row[x] = argb;
        }
        return surf->Unlock(nullptr) == kDD_OK;
    };

    constexpr uint32_t kMainW = 64u;
    constexpr uint32_t kMainH = 64u;
    IDirectDrawSurface7* mainRt = createSurface(kMainW, kMainH, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainZ = createSurface(kMainW, kMainH, kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY, PixelFormat::Z24);
    if (mainRt && mainZ) {
        EXPECT(mainRt->AddAttachedSurface(mainZ) == kDD_OK);
    }

    IDirect3DDevice7* dev = nullptr;
    if (d3d && mainRt) {
        EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRt, &dev) == kD3D_OK && dev != nullptr);
    }

    D3D11Backend* backend = ddImpl->GetD3D11Backend();
    Dx7Surface* mainRtImpl = Dx7Surface::FromInterface(mainRt);

    auto readMainPx = [&](uint32_t x, uint32_t y, uint8_t outRgba[4]) -> bool {
        std::vector<uint8_t> rb;
        uint32_t rw = 0u, rh = 0u;
        if (!backend || !mainRtImpl || !backend->ReadbackTexture2D(mainRtImpl->GetGpuTexture(), 0u, rb, rw, rh)) {
            return false;
        }
        if (x >= rw || y >= rh) return false;
        std::memcpy(outRgba, &rb[(y * rw + x) * 4u], 4u);
        return true;
    };

    const WORD quadIdx[6] = {0u, 1u, 2u, 0u, 2u, 3u};

    if (dev && d3d && mainRt && backend) {
        // --- 1. Lit 3D FVF 0x112 mesh with directional sun + ambient + MultiplyTransform ---
        {
            struct V112 { float x, y, z, nx, ny, nz, u, v; };
            static_assert(sizeof(V112) == 32);

            D3DVERTEXBUFFERDESC vbDesc{sizeof(D3DVERTEXBUFFERDESC), kD3DVBCAPS_WRITEONLY, 0x112u, 4u};
            IDirect3DVertexBuffer7* meshVb = nullptr;
            EXPECT(d3d->CreateVertexBuffer(&vbDesc, &meshVb, 0u) == kD3D_OK && meshVb != nullptr);
            if (meshVb) {
                void* p = nullptr;
                EXPECT(meshVb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY, &p, nullptr) == kD3D_OK);
                auto* v = static_cast<V112*>(p);
                // Local quad at x in [-3, -1]; world translation (+2, 0, 0) centers it in [-1, +1].
                v[0] = {-3.0f,  1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f};
                v[1] = {-1.0f,  1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 1.0f, 0.0f};
                v[2] = {-1.0f, -1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 1.0f, 1.0f};
                v[3] = {-3.0f, -1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f};
                EXPECT(meshVb->Unlock() == kD3D_OK);

                D3DMATRIX id = MakeIdentityD3DMatrix();
                D3DMATRIX tx1 = MakeIdentityD3DMatrix();
                tx1.m[3][0] = 1.0f;
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, &tx1) == kD3D_OK);
                EXPECT(dev->MultiplyTransform(kD3DTRANSFORMSTATE_WORLD, &tx1) == kD3D_OK); // total +2.0 X
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, &id) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &id) == kD3D_OK);

                D3DMATERIAL7 mat{};
                mat.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
                mat.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
                EXPECT(dev->SetMaterial(&mat) == kD3D_OK);

                D3DLIGHT7 sun{};
                sun.dltType = kD3DLIGHT_DIRECTIONAL;
                sun.dcvDiffuse = {0.6f, 0.3f, 0.0f, 1.0f};
                sun.dvDirection = {0.0f, 0.0f, 1.0f}; // L = (0, 0, -1), NdotL = 1.0
                EXPECT(dev->SetLight(0u, &sun) == kD3D_OK);
                EXPECT(dev->LightEnable(0u, TRUE) == kD3D_OK);

                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_AMBIENT, 0xFF333333u) == kD3D_OK); // ~0.2
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitiveVB(kD3DPT_TRIANGLELIST, meshVb, 0u, 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                uint8_t px[4]{};
                // Expected RGB = (0.2 + 0.6, 0.2 + 0.3, 0.2 + 0.0) = (204, 128, 51)
                EXPECT(readMainPx(32u, 32u, px) && PixelNear(px, 204u, 128u, 51u, 255u, 4u));
                meshVb->Release();
            }
        }

        // --- 2. 2D XYZRHW UI quads (0x144 colorkey + alpha blend & 0x1C4 semi-transparent overlay) ---
        {
            IDirectDrawSurface7* uiTex = createSurface(16u, 16u, kDDSCAPS_TEXTURE, PixelFormat::X8R8G8B8);
            if (uiTex) {
                DDSURFACEDESC2 ld{};
                ld.dwSize = sizeof(ld);
                EXPECT(uiTex->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
                for (DWORD y = 0u; y < 16u; ++y) {
                    auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
                    for (DWORD x = 0u; x < 16u; ++x) {
                        // Left half magenta colorkey (0x00FF00FF), right half cyan (0x0000FFFF).
                        row[x] = (x < 8u) ? 0x00FF00FFu : 0x0000FFFFu;
                    }
                }
                EXPECT(uiTex->Unlock(nullptr) == kDD_OK);

                DDCOLORKEY ck{0x00FF00FFu, 0x00FF00FFu};
                EXPECT(uiTex->SetColorKey(kDDCKEY_SRCBLT, &ck) == kDD_OK);

                struct V144 { float x, y, z, rhw; DWORD diff; float u, v; };
                const V144 uiQuad[4] = {
                    {-0.5f,          -0.5f,          0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
                    {kMainW - 0.5f,  -0.5f,          0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
                    {kMainW - 0.5f,  kMainH - 0.5f,  0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
                    {-0.5f,          kMainH - 0.5f,  0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
                };

                // Clear backbuffer to YELLOW (255, 255, 0).
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFFFFFF00u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_SRCBLEND, kD3DBLEND_SRCALPHA) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_DESTBLEND, kD3DBLEND_INVSRCALPHA) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, uiTex) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_MAGFILTER, kD3DTFG_POINT) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_MINFILTER, kD3DTFN_POINT) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG2, kD3DTA_DIFFUSE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAOP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x144u, const_cast<V144*>(uiQuad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);

                // Overlay a 50%-alpha RED 0x1C4 quad over the bottom half [0..64, 32..64].
                struct V1C4 { float x, y, z, rhw; DWORD diff; DWORD spec; float u, v; };
                const V1C4 overlayQuad[4] = {
                    {-0.5f,          31.5f,          0.5f, 1.0f, 0x80FF0000u, 0xFF000000u, 0.0f, 0.0f},
                    {kMainW - 0.5f,  31.5f,          0.5f, 1.0f, 0x80FF0000u, 0xFF000000u, 1.0f, 0.0f},
                    {kMainW - 0.5f,  kMainH - 0.5f,  0.5f, 1.0f, 0x80FF0000u, 0xFF000000u, 1.0f, 1.0f},
                    {-0.5f,          kMainH - 0.5f,  0.5f, 1.0f, 0x80FF0000u, 0xFF000000u, 0.0f, 1.0f},
                };
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x1C4u, const_cast<V1C4*>(overlayQuad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                uint8_t px[4]{};
                // Top-left (16, 16): colorkeyed transparent -> stayed YELLOW (255, 255, 0)
                EXPECT(readMainPx(16u, 16u, px) && PixelNear(px, 255u, 255u, 0u, 255u, 4u));
                // Top-right (48, 16): opaque cyan -> CYAN (0, 255, 255)
                EXPECT(readMainPx(48u, 16u, px) && PixelNear(px, 0u, 255u, 255u, 255u, 4u));
                // Bottom-right (48, 48): 50% red over cyan -> RGB ~(128, 128, 128), A = 0.5*0.5 + 0.5*1.0 ~= 191
                EXPECT(readMainPx(48u, 48u, px) && PixelNear(px, 128u, 128u, 128u, 191u, 5u));

                uiTex->Release();
            }
        }

        // --- 3. TRIANGLEFAN rendering (both non-indexed DrawPrimitive and indexed DrawIndexedPrimitive) ---
        {
            struct V044 { float x, y, z, rhw; DWORD diff; };
            // 4-vertex fan covering left half [0..32, 0..64] in GREEN (non-indexed).
            const V044 leftFan[4] = {
                {-0.5f, -0.5f, 0.5f, 1.0f, 0xFF00FF00u},
                {31.5f, -0.5f, 0.5f, 1.0f, 0xFF00FF00u},
                {31.5f, 63.5f, 0.5f, 1.0f, 0xFF00FF00u},
                {-0.5f, 63.5f, 0.5f, 1.0f, 0xFF00FF00u},
            };
            // 5-vertex fan covering right half [32..64, 0..64] in MAGENTA (indexed, hub at center).
            const V044 rightFan[6] = {
                {48.0f, 32.0f, 0.5f, 1.0f, 0xFFFF00FFu}, // 0: hub
                {31.5f, -0.5f, 0.5f, 1.0f, 0xFFFF00FFu}, // 1: TL
                {63.5f, -0.5f, 0.5f, 1.0f, 0xFFFF00FFu}, // 2: TR
                {63.5f, 63.5f, 0.5f, 1.0f, 0xFFFF00FFu}, // 3: BR
                {31.5f, 63.5f, 0.5f, 1.0f, 0xFFFF00FFu}, // 4: BL
                {31.5f, -0.5f, 0.5f, 1.0f, 0xFFFF00FFu}, // 5: close
            };
            const WORD fanIdx[6] = {0u, 1u, 2u, 3u, 4u, 5u};

            EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(dev->BeginScene() == kD3D_OK);
            EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
            EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
            EXPECT(dev->DrawPrimitive(kD3DPT_TRIANGLEFAN, 0x044u, const_cast<V044*>(leftFan), 4u, 0u) == kD3D_OK);
            EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLEFAN, 0x044u, const_cast<V044*>(rightFan), 6u, const_cast<WORD*>(fanIdx), 6u, 0u) == kD3D_OK);
            EXPECT(dev->EndScene() == kD3D_OK);

            uint8_t px[4]{};
            // Verify both triangles of leftFan and all 4 quadrants of rightFan.
            EXPECT(readMainPx(8u, 8u, px) && PixelNear(px, 0u, 255u, 0u, 255u, 2u));
            EXPECT(readMainPx(24u, 56u, px) && PixelNear(px, 0u, 255u, 0u, 255u, 2u));
            EXPECT(readMainPx(40u, 10u, px) && PixelNear(px, 255u, 0u, 255u, 255u, 2u));
            EXPECT(readMainPx(56u, 52u, px) && PixelNear(px, 255u, 0u, 255u, 255u, 2u));
        }

        // --- 4. ALPHATESTENABLE discard (passing vs discarded pixels) ---
        {
            IDirectDrawSurface7* alphaTex = createSurface(16u, 16u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
            if (alphaTex) {
                DDSURFACEDESC2 ld{};
                ld.dwSize = sizeof(ld);
                EXPECT(alphaTex->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
                for (DWORD y = 0u; y < 16u; ++y) {
                    auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
                    for (DWORD x = 0u; x < 16u; ++x) {
                        // Left half alpha=220 (GREEN, passes > 128), right half alpha=40 (RED, discarded).
                        row[x] = (x < 8u) ? 0xDC00FF00u : 0x28FF0000u;
                    }
                }
                EXPECT(alphaTex->Unlock(nullptr) == kDD_OK);

                struct V144 { float x, y, z, rhw; DWORD diff; float u, v; };
                const V144 q[4] = {
                    {-0.5f,          -0.5f,          0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
                    {kMainW - 0.5f,  -0.5f,          0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
                    {kMainW - 0.5f,  kMainH - 0.5f,  0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
                    {-0.5f,          kMainH - 0.5f,  0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
                };

                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF0000FFu, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHAREF, 128u) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHAFUNC, kD3DCMP_GREATER) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, alphaTex) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAOP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x144u, const_cast<V144*>(q), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                uint8_t px[4]{};
                // Left passed -> GREEN; right discarded -> stayed BLUE!
                EXPECT(readMainPx(16u, 32u, px) && PixelNear(px, 0u, 255u, 0u, 220u, 4u));
                EXPECT(readMainPx(48u, 32u, px) && PixelNear(px, 0u, 0u, 255u, 255u, 2u));

                alphaTex->Release();
            }
        }

        // --- 5. EXP2 fog attenuation (near vs far) ---
        {
            struct V042 { float x, y, z; DWORD diff; };
            const V042 nearQuad[4] = {
                {-1.0f,  1.0f, 2.0f, 0xFFFFFFFFu},
                { 0.0f,  1.0f, 2.0f, 0xFFFFFFFFu},
                { 0.0f, -1.0f, 2.0f, 0xFFFFFFFFu},
                {-1.0f, -1.0f, 2.0f, 0xFFFFFFFFu},
            };
            const V042 farQuad[4] = {
                {0.0f,  1.0f, 15.0f, 0xFFFFFFFFu},
                {1.0f,  1.0f, 15.0f, 0xFFFFFFFFu},
                {1.0f, -1.0f, 15.0f, 0xFFFFFFFFu},
                {0.0f, -1.0f, 15.0f, 0xFFFFFFFFu},
            };

            D3DMATRIX id = MakeIdentityD3DMatrix();
            D3DMATRIX proj = MakeIdentityD3DMatrix();
            proj.m[2][2] = 0.05f; // z=2 -> 0.1, z=15 -> 0.75 (both inside [0, 1])

            EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(dev->BeginScene() == kD3D_OK);
            EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, &id) == kD3D_OK);
            EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, &id) == kD3D_OK);
            EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj) == kD3D_OK);
            EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
            EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGENABLE, TRUE) == kD3D_OK);
            EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGCOLOR, 0xFF0000FFu) == kD3D_OK); // Blue fog
            EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGVERTEXMODE, kD3DFOG_EXP2) == kD3D_OK);
            EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGTABLEMODE, kD3DFOG_NONE) == kD3D_OK);
            EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGDENSITY, FloatToDwordBits(0.08f)) == kD3D_OK);
            EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
            EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x042u, const_cast<V042*>(nearQuad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
            EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x042u, const_cast<V042*>(farQuad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
            EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE) == kD3D_OK);
            EXPECT(dev->EndScene() == kD3D_OK);

            uint8_t pxNear[4]{};
            uint8_t pxFar[4]{};
            // Near: exp(-(0.16)^2) = 0.9747 -> R=G=249, B=255
            // Far:  exp(-(1.20)^2) = 0.2369 -> R=G=60,  B=255
            EXPECT(readMainPx(16u, 32u, pxNear) && PixelNear(pxNear, 249u, 249u, 255u, 255u, 4u));
            EXPECT(readMainPx(48u, 32u, pxFar) && PixelNear(pxFar, 60u, 60u, 255u, 255u, 4u));
            EXPECT(pxFar[0] < pxNear[0]);
        }

        // --- 6. StateBlock texture & render-state switching ---
        {
            IDirectDrawSurface7* texRed = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
            IDirectDrawSurface7* texGreen = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
            if (texRed && texGreen) {
                EXPECT(fillSolidArgb32(texRed, 0xFFFF0000u));
                EXPECT(fillSolidArgb32(texGreen, 0xFF00FF00u));

                DWORD sbRed = 0u;
                EXPECT(dev->BeginStateBlock() == kD3D_OK);
                EXPECT(dev->SetTexture(0u, texRed) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->EndStateBlock(&sbRed) == kD3D_OK && sbRed != 0u);

                EXPECT(dev->SetTexture(0u, texGreen) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                DWORD sbGreen = 0u;
                EXPECT(dev->CreateStateBlock(kD3DSBT_ALL, &sbGreen) == kD3D_OK && sbGreen != 0u);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);

                DWORD numPasses = 0u;
                EXPECT(dev->ValidateDevice(&numPasses) == kD3D_OK && numPasses == 1u);

                struct V144 { float x, y, z, rhw; DWORD diff; float u, v; };
                const V144 leftQ[4] = {
                    {-0.5f, -0.5f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
                    {31.5f, -0.5f, 0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
                    {31.5f, 63.5f, 0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
                    {-0.5f, 63.5f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
                };
                const V144 rightQ[4] = {
                    {31.5f, -0.5f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
                    {63.5f, -0.5f, 0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
                    {63.5f, 63.5f, 0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
                    {31.5f, 63.5f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
                };

                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->ApplyStateBlock(sbRed) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x144u, const_cast<V144*>(leftQ), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->ApplyStateBlock(sbGreen) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x144u, const_cast<V144*>(rightQ), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                uint8_t px[4]{};
                EXPECT(readMainPx(16u, 32u, px) && PixelNear(px, 255u, 0u, 0u, 255u, 2u));
                EXPECT(readMainPx(48u, 32u, px) && PixelNear(px, 0u, 255u, 0u, 255u, 2u));

                EXPECT(dev->DeleteStateBlock(sbRed) == kD3D_OK);
                EXPECT(dev->DeleteStateBlock(sbGreen) == kD3D_OK);
                EXPECT(dev->ApplyStateBlock(sbRed) == kD3DERR_INVALIDSTATEBLOCK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
            }
            if (texGreen) texGreen->Release();
            if (texRed) texRed->Release();
        }

        // --- 7. Terrain ProcessVertices (0x252 -> 0x2C4) + Stage 1 MODULATE2X ---
        {
            struct TerrainV252 {
                float x, y, z;
                float nx, ny, nz;
                DWORD diffuse;
                float u0, v0;
                float u1, v1;
            };
            static_assert(sizeof(TerrainV252) == 44);

            D3DVERTEXBUFFERDESC srcDesc{sizeof(D3DVERTEXBUFFERDESC), 0u, 0x252u, 4u};
            D3DVERTEXBUFFERDESC dstDesc{sizeof(D3DVERTEXBUFFERDESC), kD3DVBCAPS_SYSTEMMEMORY, 0x2C4u, 4u};
            IDirect3DVertexBuffer7* srcVb = nullptr;
            IDirect3DVertexBuffer7* dstVb = nullptr;
            EXPECT(d3d->CreateVertexBuffer(&srcDesc, &srcVb, 0u) == kD3D_OK);
            EXPECT(d3d->CreateVertexBuffer(&dstDesc, &dstVb, 0u) == kD3D_OK);

            IDirectDrawSurface7* baseTile = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
            IDirectDrawSurface7* shadowNeutral = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
            IDirectDrawSurface7* shadowDark = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);

            if (srcVb && dstVb && baseTile && shadowNeutral && shadowDark) {
                EXPECT(fillSolidArgb32(baseTile, 0xFFC8C8C8u));       // 200/255
                EXPECT(fillSolidArgb32(shadowNeutral, 0xFF808080u));  // 128/255 -> *2 ~= 1.0
                EXPECT(fillSolidArgb32(shadowDark, 0xFF404040u));     // 64/255  -> *2 ~= 0.5

                void* rawSrc = nullptr;
                EXPECT(srcVb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY, &rawSrc, nullptr) == kD3D_OK);
                auto* sv = static_cast<TerrainV252*>(rawSrc);
                // World-space quad offset by -10 in X; captured WORLD translates +10 in X to [-1, +1].
                sv[0] = {-11.0f,  1.0f, 0.5f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f, 0.0f, 0.0f};
                sv[1] = { -9.0f,  1.0f, 0.5f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f, 1.0f, 0.0f};
                sv[2] = { -9.0f, -1.0f, 0.5f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 1.0f, 1.0f, 1.0f};
                sv[3] = {-11.0f, -1.0f, 0.5f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 1.0f, 0.0f, 1.0f};
                EXPECT(srcVb->Unlock() == kD3D_OK);

                D3DMATRIX capWorld = MakeIdentityD3DMatrix();
                capWorld.m[3][0] = 10.0f;
                D3DMATRIX id = MakeIdentityD3DMatrix();
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, &capWorld) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, &id) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &id) == kD3D_OK);

                D3DMATERIAL7 mat{};
                mat.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
                mat.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
                EXPECT(dev->SetMaterial(&mat) == kD3D_OK);

                D3DLIGHT7 sun{};
                sun.dltType = kD3DLIGHT_DIRECTIONAL;
                sun.dcvDiffuse = {0.8f, 0.4f, 0.2f, 1.0f};
                sun.dvDirection = {0.0f, -1.0f, 0.0f}; // Shining down -Y onto normal +Y -> NdotL = 1.0
                EXPECT(dev->SetLight(0u, &sun) == kD3D_OK);
                EXPECT(dev->LightEnable(0u, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_AMBIENT, 0xFF333333u) == kD3D_OK); // ~0.2

                EXPECT(dstVb->ProcessVertices(
                    kD3DVOP_TRANSFORM | kD3DVOP_LIGHT | kD3DVOP_CLIP, 0u, 4u, srcVb, 0u, dev, 0u
                ) == kD3D_OK);

                // Deliberately clobber live WORLD off-screen to prove captured pvLink.world is used.
                D3DMATRIX offscreenWorld = MakeIdentityD3DMatrix();
                offscreenWorld.m[3][0] = 500.0f;
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, &offscreenWorld) == kD3D_OK);

                // Stage 0 = baseTile * DIFFUSE; Stage 1 = shadow * CURRENT * 2 (MODULATE2X).
                EXPECT(dev->SetTexture(0u, baseTile) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG2, kD3DTA_DIFFUSE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_TEXCOORDINDEX, 0u) == kD3D_OK);

                EXPECT(dev->SetTexture(1u, shadowNeutral) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_MODULATE2X) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG2, kD3DTA_CURRENT) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_TEXCOORDINDEX, 1u) == kD3D_OK);

                Dx7Direct3DDevice* devImpl = Dx7Direct3DDevice::FromInterface(dev);
                const uint64_t pvBefore = devImpl ? devImpl->GetProcessVerticesDrawCount() : 0u;

                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitiveVB(kD3DPT_TRIANGLELIST, dstVb, 0u, 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);
                EXPECT(devImpl && devImpl->GetProcessVerticesDrawCount() == pvBefore + 1u);

                // Lit diffuse = (min(1, 0.2+0.8)=1.0, 0.2+0.4=0.6, 0.2+0.2=0.4).
                // Base = 200/255 = 0.7843 -> Stage 0 = (200, 120, 80); Stage 1 neutral (128/255*2 = 1.0039) -> (201, 120, 80).
                uint8_t pxNeutral[4]{};
                EXPECT(readMainPx(32u, 32u, pxNeutral) && PixelNear(pxNeutral, 200u, 120u, 80u, 255u, 5u));

                // Now switch Stage 1 to shadowed 0x40404040 (64/255 * 2 = 0.502) -> ~(100, 60, 40).
                EXPECT(dev->SetTexture(1u, shadowDark) == kD3D_OK);
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitiveVB(kD3DPT_TRIANGLELIST, dstVb, 0u, 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                uint8_t pxShadow[4]{};
                EXPECT(readMainPx(32u, 32u, pxShadow) && PixelNear(pxShadow, 100u, 60u, 40u, 255u, 5u));

                // Verify ProcessVertices WITHOUT kD3DVOP_LIGHT forces LIGHTING = FALSE on pvLink replay.
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, &capWorld) == kD3D_OK);
                EXPECT(dstVb->ProcessVertices(kD3DVOP_TRANSFORM, 0u, 4u, srcVb, 0u, dev, 0u) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->SetTexture(1u, nullptr) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitiveVB(kD3DPT_TRIANGLELIST, dstVb, 0u, 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);
                // Unlit vertex diffuse is white 0xFFFFFFFF (not tinted by sun!).
                uint8_t pxUnlit[4]{};
                EXPECT(readMainPx(32u, 32u, pxUnlit) && PixelNear(pxUnlit, 255u, 255u, 255u, 255u, 2u));
            }

            if (shadowDark) shadowDark->Release();
            if (shadowNeutral) shadowNeutral->Release();
            if (baseTile) baseTile->Release();
            if (dstVb) dstVb->Release();
            if (srcVb) srcVb->Release();
        }

        // --- 8. Full RTT Lifecycle (DXATextureRender Strategy 0) + Post-RenderSurfaceToTarget Draw ---
        {
            constexpr uint32_t kRttW = 128u;
            constexpr uint32_t kRttH = 128u;
            IDirectDrawSurface7* rttTex = createSurface(
                kRttW, kRttH, kDDSCAPS_TEXTURE | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY, PixelFormat::A8R8G8B8
            );
            IDirectDrawSurface7* rttZ = createSurface(
                kRttW, kRttH, kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY, PixelFormat::Z16
            );
            IDirectDrawSurface7* badZ = createSurface(
                64u, 64u, kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY, PixelFormat::Z16
            );
            IDirectDrawSurface7* scratchDst = createSurface(
                64u, 64u, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8
            );

            if (rttTex && rttZ && badZ && scratchDst) {
                // Verify mismatched Z-buffer is rejected cleanly by SetRenderTarget without mutating state.
                EXPECT(rttTex->AddAttachedSurface(badZ) == kDD_OK);
                EXPECT(dev->SetRenderTarget(rttTex, 0u) == kDDERR_INVALIDPARAMS);
                IDirectDrawSurface7* stillMain = nullptr;
                EXPECT(dev->GetRenderTarget(&stillMain) == kD3D_OK && stillMain == mainRt);
                if (stillMain) stillMain->Release();
                EXPECT(rttTex->DeleteAttachedSurface(0u, badZ) == kDD_OK);

                // Attach compatible 128x128 Z-buffer (Strategy 0: direct texture + Z).
                EXPECT(rttTex->AddAttachedSurface(rttZ) == kDD_OK);

                IDirectDrawSurface7* savedRt = nullptr;
                EXPECT(dev->GetRenderTarget(&savedRt) == kD3D_OK && savedRt == mainRt);

                EXPECT(dev->SetRenderTarget(rttTex, 0u) == kD3D_OK);
                D3DVIEWPORT7 vp{};
                EXPECT(dev->GetViewport(&vp) == kD3D_OK);
                EXPECT(vp.dwX == 0u && vp.dwY == 0u && vp.dwWidth == kRttW && vp.dwHeight == kRttH);

                // Clear RTT to dark teal (16, 32, 48) + Z = 1.0f.
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF102030u, 1.0f, 0u) == kD3D_OK);

                // Exercise SRV/RTV hazard guard: bind rttTex while it is active RT, then draw!
                struct V042 { float x, y, z; DWORD diff; };
                const V042 nearOrange[4] = {
                    {-0.5f,  0.5f, 0.25f, 0xFFFF8000u},
                    { 0.5f,  0.5f, 0.25f, 0xFFFF8000u},
                    { 0.5f, -0.5f, 0.25f, 0xFFFF8000u},
                    {-0.5f, -0.5f, 0.25f, 0xFFFF8000u},
                };
                const V042 farPurple[4] = {
                    {-0.5f,  0.5f, 0.75f, 0xFF8000FFu},
                    { 0.5f,  0.5f, 0.75f, 0xFF8000FFu},
                    { 0.5f, -0.5f, 0.75f, 0xFF8000FFu},
                    {-0.5f, -0.5f, 0.75f, 0xFF8000FFu},
                };

                D3DMATRIX id = MakeIdentityD3DMatrix();
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, &id) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, &id) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &id) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZFUNC, kD3DCMP_LESSEQUAL) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, rttTex) == kD3D_OK); // Same surface as RT: must NOT cause SRV/RTV hazard!
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG2, kD3DTA_DIFFUSE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x042u, const_cast<V042*>(nearOrange), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                // Far purple drawn second at z=0.75 must be occluded by nearOrange (z=0.25) in RTT Z-buffer!
                EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x042u, const_cast<V042*>(farPurple), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                // Restore main backbuffer and verify viewport restoration.
                EXPECT(dev->SetRenderTarget(savedRt, 0u) == kD3D_OK);
                EXPECT(dev->GetViewport(&vp) == kD3D_OK);
                EXPECT(vp.dwX == 0u && vp.dwY == 0u && vp.dwWidth == kMainW && vp.dwHeight == kMainH);

                // Sample rttTex as Stage 0 texture into mainRt.
                struct V144 { float x, y, z, rhw; DWORD diff; float u, v; };
                const V144 fullQ[4] = {
                    {-0.5f,          -0.5f,          0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
                    {kMainW - 0.5f,  -0.5f,          0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
                    {kMainW - 0.5f,  kMainH - 0.5f,  0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
                    {-0.5f,          kMainH - 0.5f,  0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
                };

                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->SetTexture(0u, rttTex) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_MAGFILTER, kD3DTFG_POINT) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_MINFILTER, kD3DTFN_POINT) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x144u, const_cast<V144*>(fullQ), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                uint8_t px[4]{};
                // Center of mainRt sampled from RTT center -> ORANGE (255, 128, 0) (not far purple!)
                EXPECT(readMainPx(32u, 32u, px) && PixelNear(px, 255u, 128u, 0u, 255u, 4u));
                // Corner of mainRt sampled from RTT corner -> dark teal (16, 32, 48)
                EXPECT(readMainPx(4u, 4u, px) && PixelNear(px, 16u, 32u, 48u, 255u, 4u));

                // Verify RenderSurfaceToTarget never leaves stale bindings for a subsequent 3D draw!
                EXPECT(backend->RenderSurfaceToSurface(
                    Dx7Surface::FromInterface(rttTex), Dx7Surface::FromInterface(scratchDst), nullptr, nullptr
                ));
                const V042 postBlitCyan[4] = {
                    {-1.0f,  1.0f, 0.5f, 0xFF00DCEEu},
                    { 1.0f,  1.0f, 0.5f, 0xFF00DCEEu},
                    { 1.0f, -1.0f, 0.5f, 0xFF00DCEEu},
                    {-1.0f, -1.0f, 0.5f, 0xFF00DCEEu},
                };
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(kD3DPT_TRIANGLELIST, 0x042u, const_cast<V042*>(postBlitCyan), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);
                EXPECT(readMainPx(32u, 32u, px) && PixelNear(px, 0u, 220u, 238u, 255u, 3u));

                if (savedRt) savedRt->Release();
            }

            if (scratchDst) scratchDst->Release();
            if (badZ) badZ->Release();
            if (rttZ) rttZ->Release();
            if (rttTex) rttTex->Release();
        }
    }

    if (dev) EXPECT(dev->Release() == 0u);
    if (mainZ) mainZ->Release();
    if (mainRt) mainRt->Release();
    if (d3d) d3d->Release();
    dd7->Release();

    EXPECT(Dx7Direct3DDevice::GetLiveDeviceCount() == baselineDevs);
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurfs);
    EXPECT(Dx7VertexBuffer::GetLiveVertexBufferCount() == baselineVbs);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

// ---------------------------------------------------------------------------
// Slice 3 Task 1 (S2-07): Pass-Tag Bridge State, Gating & Slice 2 Follow-ups (f1/f3/f7)
// ---------------------------------------------------------------------------

void TestBridgeStateAndSlice2Followups() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    // --- Part A: Bridge SceneMode, PassTag & all 4 ShouldSkipStockShadowRtt gating conditions ---
    {
        ResetBridgeState();
        EXPECT(GetBridgeSceneMode() == SceneMode::Unknown);
        EXPECT(GetBridgePassTag() == PassTag::Default);
        EXPECT(!IsBridgeCsmReady());
        EXPECT(!ShouldSkipStockShadowRtt());

        // Valid + invalid SceneMode transitions.
        SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Start));
        EXPECT(GetBridgeSceneMode() == SceneMode::Start);
        SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));
        EXPECT(GetBridgeSceneMode() == SceneMode::Bunker);
        SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
        EXPECT(GetBridgeSceneMode() == SceneMode::Mission);
        SetBridgeSceneMode(999u);
        EXPECT(GetBridgeSceneMode() == SceneMode::Unknown);

        // Valid + invalid PassTag transitions.
        SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
        EXPECT(GetBridgePassTag() == PassTag::LandscapeTerrain);
        SetBridgePassTag(42u);
        EXPECT(GetBridgePassTag() == PassTag::Default);

        // Gate 1..4 matrix: Mission && csmReady && shadows.enabled && shadows.skipStockShadowRtt.
        SetBridgeShadowConfigOverrideForTest(true, true);
        SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
        SetBridgeCsmReady(true);
        EXPECT(IsBridgeCsmActive());
        EXPECT(ShouldSkipStockShadowRtt());

        // Gate 1: non-Mission scenes must NEVER report CSM active or skip stock shadow RTT.
        SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Unknown));
        EXPECT(!IsBridgeCsmActive());
        EXPECT(!ShouldSkipStockShadowRtt());
        SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Start));
        EXPECT(!IsBridgeCsmActive());
        EXPECT(!ShouldSkipStockShadowRtt());
        SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));
        EXPECT(!IsBridgeCsmActive());
        EXPECT(!ShouldSkipStockShadowRtt());
        SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
        EXPECT(IsBridgeCsmActive());
        EXPECT(ShouldSkipStockShadowRtt());

        // Gate 2: csmReady == false disables both IsBridgeCsmActive and skip.
        SetBridgeCsmReady(false);
        EXPECT(!IsBridgeCsmActive());
        EXPECT(!ShouldSkipStockShadowRtt());
        SetBridgeCsmReady(true);
        EXPECT(IsBridgeCsmActive());
        EXPECT(ShouldSkipStockShadowRtt());

        // Gate 3: shadows.enabled == false disables both IsBridgeCsmActive and skip.
        SetBridgeShadowConfigOverrideForTest(false, true);
        EXPECT(!IsBridgeCsmActive());
        EXPECT(!ShouldSkipStockShadowRtt());

        // Gate 4: shadows.skipStockShadowRtt == false keeps CSM active while disabling skip.
        SetBridgeShadowConfigOverrideForTest(true, false);
        EXPECT(IsBridgeCsmActive());
        EXPECT(!ShouldSkipStockShadowRtt());

        // Both config flags false disables both.
        SetBridgeShadowConfigOverrideForTest(false, false);
        EXPECT(!IsBridgeCsmActive());
        EXPECT(!ShouldSkipStockShadowRtt());

        // Clearing override falls back to default GetDx7Config() (enabled=true, skipStockShadowRtt=false).
        ClearBridgeShadowConfigOverrideForTest();
        EXPECT(IsBridgeCsmActive());
        EXPECT(!ShouldSkipStockShadowRtt());

        ResetBridgeState();
        EXPECT(GetBridgeSceneMode() == SceneMode::Unknown);
        EXPECT(GetBridgePassTag() == PassTag::Default);
        EXPECT(!IsBridgeCsmReady());
        EXPECT(!IsBridgeCsmActive());
        EXPECT(!ShouldSkipStockShadowRtt());
    }

    // --- Part B: Slice 2 follow-up f1 (colorkeyed primary Blt with kDDBLT_KEYSRC) ---
    {
        const int64_t baselineSurfs = Dx7Surface::GetLiveSurfaceCount();
        const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

        HiddenTestWindow win;
        EXPECT(win.Create(64, 64));
        if (win.hwnd) {
            IDirectDraw7* dd7 = nullptr;
            EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
            if (dd7) {
                auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
                D3D11BackendOptions opts{};
                opts.forceWarp = true;
                opts.overrideVSync = true;
                opts.vsyncValue = false;
                ddImpl->ConfigureD3D11Backend(opts);
                EXPECT(dd7->SetCooperativeLevel(win.hwnd, 0x0008u) == kDD_OK); // DDSCL_NORMAL
                EXPECT(dd7->SetDisplayMode(320, 200, 32, 60, 0) == kDD_OK);

                DDSURFACEDESC2 priDesc{};
                priDesc.dwSize = sizeof(priDesc);
                priDesc.dwFlags = kDDSD_CAPS;
                priDesc.ddsCaps.dwCaps = kDDSCAPS_PRIMARYSURFACE;
                IDirectDrawSurface7* primary = nullptr;
                EXPECT(dd7->CreateSurface(&priDesc, &primary, nullptr) == kDD_OK);

                DDSURFACEDESC2 srcDesc{};
                srcDesc.dwSize = sizeof(srcDesc);
                srcDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                srcDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE;
                srcDesc.dwWidth = 64u;
                srcDesc.dwHeight = 64u;
                srcDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
                IDirectDrawSurface7* staging = nullptr;
                IDirectDrawSurface7* src = nullptr;
                EXPECT(dd7->CreateSurface(&srcDesc, &staging, nullptr) == kDD_OK);
                EXPECT(dd7->CreateSurface(&srcDesc, &src, nullptr) == kDD_OK);

                if (primary && staging && src) {
                    // Fill primary with solid BLUE (0xFF0000FF).
                    DDBLTFX fillBlue{};
                    fillBlue.dwSize = sizeof(fillBlue);
                    fillBlue.dwFillColor = 0xFF0000FFu;
                    EXPECT(primary->Blt(nullptr, nullptr, nullptr, kDDBLT_COLORFILL, &fillBlue) == kDD_OK);

                    // Populate staging: left half RED (0xFFFF0000), right half MAGENTA (0xFFFF00FF).
                    DDSURFACEDESC2 ld{};
                    ld.dwSize = sizeof(ld);
                    EXPECT(staging->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
                    for (DWORD y = 0; y < ld.dwHeight; ++y) {
                        auto* row = reinterpret_cast<uint32_t*>(
                            static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
                        for (DWORD x = 0; x < ld.dwWidth; ++x) {
                            row[x] = (x < 32u) ? 0xFFFF0000u : 0xFFFF00FFu;
                        }
                    }
                    EXPECT(staging->Unlock(nullptr) == kDD_OK);

                    // Render staging -> src on GPU so src is GPU-authoritative (exercises skipCpuPrimaryBlt guard too).
                    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
                    EXPECT(backend != nullptr);
                    if (backend) {
                        EXPECT(backend->RenderSurfaceToSurface(
                            Dx7Surface::FromInterface(staging),
                            Dx7Surface::FromInterface(src),
                            nullptr,
                            nullptr
                        ));
                        EXPECT(Dx7Surface::FromInterface(src)->IsGpuAuthoritative());

                        // Set MAGENTA as DDCKEY_SRCBLT colorkey on src.
                        DDCOLORKEY ck{0xFFFF00FFu, 0xFFFF00FFu};
                        EXPECT(src->SetColorKey(kDDCKEY_SRCBLT, &ck) == kDD_OK);

                        RECT srcRc{0, 0, 64, 64};
                        EXPECT(primary->Blt(nullptr, src, &srcRc, kDDBLT_WAIT | kDDBLT_KEYSRC, nullptr) == kDD_OK);

                        std::vector<uint8_t> rb;
                        uint32_t rw = 0u, rh = 0u;
                        EXPECT(backend->ReadbackSwapChainBackBuffer(rb, rw, rh));
                        EXPECT(rw == 64u && rh == 64u);
                        // Left half must be RED; right half must keep primary's BLUE (magenta keyed out!).
                        EXPECT(PixelNear(&rb[(32u * rw + 16u) * 4u], 255u, 0u, 0u, 255u, 3u));
                        EXPECT(PixelNear(&rb[(32u * rw + 48u) * 4u], 0u, 0u, 255u, 255u, 3u));
                    }
                }

                if (src) src->Release();
                if (staging) staging->Release();
                if (primary) primary->Release();
                dd7->Release();
            }
        }

        EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurfs);
        EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
    }

    // --- Part C: Slice 2 follow-up f7 (Dx7Direct3DDevice::GetCaps preserves deviceGuid_) ---
    {
        const int64_t baselineDevs = Dx7Direct3DDevice::GetLiveDeviceCount();
        const int64_t baselineSurfs = Dx7Surface::GetLiveSurfaceCount();
        const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

        IDirectDraw7* dd7 = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
        if (dd7) {
            auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
            D3D11BackendOptions opts{};
            opts.forceWarp = true;
            opts.overrideVSync = true;
            opts.vsyncValue = false;
            ddImpl->ConfigureD3D11Backend(opts);

            IDirect3D7* d3d = nullptr;
            EXPECT(dd7->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

            DDSURFACEDESC2 rtDesc{};
            rtDesc.dwSize = sizeof(rtDesc);
            rtDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
            rtDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE;
            rtDesc.dwWidth = 32u;
            rtDesc.dwHeight = 32u;
            rtDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
            IDirectDrawSurface7* rt = nullptr;
            EXPECT(dd7->CreateSurface(&rtDesc, &rt, nullptr) == kDD_OK);

            if (d3d && rt) {
                IDirect3DDevice7* halDev = nullptr;
                EXPECT(d3d->CreateDevice(kIID_IDirect3DHALDevice, rt, &halDev) == kD3D_OK && halDev != nullptr);
                if (halDev) {
                    D3DDEVICEDESC7 caps{};
                    EXPECT(halDev->GetCaps(&caps) == kD3D_OK);
                    EXPECT(GuidEquals(caps.deviceGUID, kIID_IDirect3DHALDevice));
                    EXPECT(!GuidEquals(caps.deviceGUID, kIID_IDirect3DTnLHalDevice));
                    EXPECT(halDev->Release() == 0u);
                }

                IDirect3DDevice7* rgbDev = nullptr;
                EXPECT(d3d->CreateDevice(kIID_IDirect3DRGBDevice, rt, &rgbDev) == kD3D_OK && rgbDev != nullptr);
                if (rgbDev) {
                    D3DDEVICEDESC7 caps{};
                    EXPECT(rgbDev->GetCaps(&caps) == kD3D_OK);
                    EXPECT(GuidEquals(caps.deviceGUID, kIID_IDirect3DRGBDevice));
                    EXPECT(rgbDev->Release() == 0u);
                }
            }

            if (rt) rt->Release();
            if (d3d) d3d->Release();
            dd7->Release();
        }

        EXPECT(Dx7Direct3DDevice::GetLiveDeviceCount() == baselineDevs);
        EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurfs);
        EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
    }
}

// ---------------------------------------------------------------------------
// Slice 3 Task 2 (S2-08): 2-Cascade CSM Math, Texel Snapping & Pullback Tests
// ---------------------------------------------------------------------------

namespace {

bw::dx7::D3DMATRIX MakeLookAtLhForTest(
    float eyeX, float eyeY, float eyeZ,
    float atX, float atY, float atZ,
    float upX, float upY, float upZ
) {
    using namespace bw::dx7;
    auto norm = [](float& x, float& y, float& z) {
        const float len = std::sqrt(x * x + y * y + z * z);
        if (len > 1.0e-6f) {
            x /= len;
            y /= len;
            z /= len;
        }
    };
    float zx = atX - eyeX, zy = atY - eyeY, zz = atZ - eyeZ;
    norm(zx, zy, zz);

    float xx = upY * zz - upZ * zy;
    float xy = upZ * zx - upX * zz;
    float xz = upX * zy - upY * zx;
    norm(xx, xy, xz);

    const float yx = zy * xz - zz * xy;
    const float yy = zz * xx - zx * xz;
    const float yz = zx * xy - zy * xx;

    D3DMATRIX m = MakeIdentityD3DMatrix();
    m.m[0][0] = xx; m.m[0][1] = yx; m.m[0][2] = zx;
    m.m[1][0] = xy; m.m[1][1] = yy; m.m[1][2] = zy;
    m.m[2][0] = xz; m.m[2][1] = yz; m.m[2][2] = zz;
    m.m[3][0] = -(eyeX * xx + eyeY * xy + eyeZ * xz);
    m.m[3][1] = -(eyeX * yx + eyeY * yy + eyeZ * yz);
    m.m[3][2] = -(eyeX * zx + eyeY * zy + eyeZ * zz);
    return m;
}

bw::dx7::D3DMATRIX MakePerspectiveFovLhForTest(float fovYRad, float aspect, float zn, float zf) {
    bw::dx7::D3DMATRIX m{};
    const float yScale = 1.0f / std::tan(fovYRad * 0.5f);
    const float xScale = yScale / aspect;
    m.m[0][0] = xScale;
    m.m[1][1] = yScale;
    m.m[2][2] = zf / (zf - zn);
    m.m[2][3] = 1.0f;
    m.m[3][2] = (-zn * zf) / (zf - zn);
    return m;
}

} // namespace

void TestCsmCascadeMathAndTexelSnapping() {
    using namespace bw::dx7;

    // 1. Resolution sanitization.
    EXPECT(SanitizeCsmResolution(512u) == 1024u);
    EXPECT(SanitizeCsmResolution(1024u) == 1024u);
    EXPECT(SanitizeCsmResolution(2048u) == 2048u);
    EXPECT(SanitizeCsmResolution(4096u) == 4096u);
    EXPECT(SanitizeCsmResolution(8192u) == 4096u);

    // 2. General 4x4 inversion accuracy & singular rejection.
    const D3DMATRIX viewA = MakeLookAtLhForTest(0.0f, 20.0f, -25.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
    const D3DMATRIX projA = MakePerspectiveFovLhForTest(1.0471975f, 1.3333333f, 1.0f, 500.0f);
    D3DMATRIX invView{};
    D3DMATRIX invProj{};
    EXPECT(InvertD3DMatrix(viewA, invView));
    EXPECT(InvertD3DMatrix(projA, invProj));
    const D3DMATRIX prodV = MultiplyD3DMatrix(viewA, invView);
    const D3DMATRIX prodP = MultiplyD3DMatrix(projA, invProj);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const float expected = (r == c) ? 1.0f : 0.0f;
            EXPECT(std::fabs(prodV.m[r][c] - expected) < 1.0e-4f);
            EXPECT(std::fabs(prodP.m[r][c] - expected) < 1.0e-4f);
        }
    }
    D3DMATRIX zeroMat{};
    D3DMATRIX singularOut{};
    EXPECT(!InvertD3DMatrix(zeroMat, singularOut));

    // 3. 3-cascade calculation with default splits (18m / 55m / 135m), default 4096 resolution,
    //    overlap ranges, and vertical sun fallback (both Y-up and Z-up).
    static_assert(kCsmCascadeCount == 3u, "CSM must use 3 cascades");
    {
        CsmFrameData defFrame{};
        EXPECT(defFrame.resolution == 4096u);
        EXPECT(std::fabs(defFrame.splitDistances[0] - 18.0f) < 1.0e-5f);
        EXPECT(std::fabs(defFrame.splitDistances[1] - 55.0f) < 1.0e-5f);
        EXPECT(std::fabs(defFrame.splitDistances[2] - 135.0f) < 1.0e-5f);
        EXPECT(std::fabs(defFrame.softness - 0.65f) < 1.0e-5f);
        EXPECT(std::fabs(defFrame.strength - 0.85f) < 1.0e-5f);
    }

    ShadowsConfig cfg{};
    EXPECT(cfg.resolution == 4096u);
    EXPECT(std::fabs(cfg.cascade0Distance - 18.0f) < 1.0e-5f);
    EXPECT(std::fabs(cfg.cascade1Distance - 55.0f) < 1.0e-5f);
    EXPECT(std::fabs(cfg.cascade2Distance - 135.0f) < 1.0e-5f);
    EXPECT(std::fabs(cfg.softness - 0.65f) < 1.0e-5f);
    EXPECT(std::fabs(cfg.strength - 0.85f) < 1.0e-5f);

    const D3DVECTOR suns[3] = {
        {0.5f, -0.8f, 0.3f},   // Angled sun
        {0.0f, -1.0f, 0.0f},   // Straight down Y-up
        {0.0f,  0.0f, -1.0f},  // Straight down Z-up (SoA vertical sun fallback)
    };
    for (const D3DVECTOR& sun : suns) {
        const CsmFrameData frame = ComputeCsmCascades(viewA, projA, sun, cfg);
        EXPECT(frame.valid);
        EXPECT(frame.resolution == 4096u);
        EXPECT(std::fabs(frame.softness - 0.65f) < 1.0e-5f);
        EXPECT(std::fabs(frame.strength - 0.85f) < 1.0e-5f);
        EXPECT(std::fabs(frame.splitDistances[0] - 18.0f) < 1.0e-3f);
        EXPECT(std::fabs(frame.splitDistances[1] - 55.0f) < 1.0e-3f);
        EXPECT(std::fabs(frame.splitDistances[2] - 135.0f) < 1.0e-3f);
        EXPECT(std::fabs(frame.cascades[0].splitNear - 1.0f) < 1.0e-3f);
        EXPECT(std::fabs(frame.cascades[0].splitFar - 18.0f) < 1.0e-3f);
        EXPECT(std::fabs(frame.cascades[1].splitNear - 18.0f * 0.80f) < 1.0e-3f);
        EXPECT(std::fabs(frame.cascades[1].splitFar - 55.0f) < 1.0e-3f);
        EXPECT(std::fabs(frame.cascades[2].splitNear - 55.0f * 0.82f) < 1.0e-3f);
        EXPECT(std::fabs(frame.cascades[2].splitFar - 135.0f) < 1.0e-3f);
        EXPECT(frame.cascades[0].worldUnitsPerTexel > 0.0f);
        EXPECT(frame.cascades[0].worldUnitsPerTexel < frame.cascades[1].worldUnitsPerTexel);
        EXPECT(frame.cascades[1].worldUnitsPerTexel < frame.cascades[2].worldUnitsPerTexel);
        EXPECT(std::fabs(frame.cameraWorldPos[0] - 0.0f) < 1.0e-3f);
        EXPECT(std::fabs(frame.cameraWorldPos[1] - 20.0f) < 1.0e-3f);
        EXPECT(std::fabs(frame.cameraWorldPos[2] - (-25.0f)) < 1.0e-3f);
    }

    // 3b. Verify doubling resolution 2048 -> 4096 halves worldUnitsPerTexel across all 3 cascades,
    //     and verify CsmTerrainConstants (b2) packing for splits, texel sizes, softness, and depthBias.
    {
        ShadowsConfig cfg2048 = cfg;
        cfg2048.resolution = 2048u;
        const CsmFrameData f2048 = ComputeCsmCascades(viewA, projA, suns[0], cfg2048);
        const CsmFrameData f4096 = ComputeCsmCascades(viewA, projA, suns[0], cfg);
        EXPECT(f2048.valid && f4096.valid);
        for (uint32_t c = 0u; c < kCsmCascadeCount; ++c) {
            EXPECT(std::fabs(f4096.cascades[c].worldUnitsPerTexel * 2.0f - f2048.cascades[c].worldUnitsPerTexel) < 1.0e-5f);
        }

        CsmTerrainConstants cb2048{};
        CsmTerrainConstants cb4096{};
        PopulateCsmTerrainConstants(&f2048, true, false, false, true, cb2048);
        PopulateCsmTerrainConstants(&f4096, true, false, false, true, cb4096);
        EXPECT(std::fabs(cb4096.cascadeSplits[0] - 18.0f) < 1.0e-3f);
        EXPECT(std::fabs(cb4096.cascadeSplits[1] - 55.0f) < 1.0e-3f);
        EXPECT(std::fabs(cb4096.cascadeSplits[2] - 135.0f) < 1.0e-3f);
        EXPECT(std::fabs(cb4096.cascadeSplits[3] - 135.0f * 0.88f) < 1.0e-3f);
        for (uint32_t c = 0u; c < kCsmCascadeCount; ++c) {
            EXPECT(std::fabs(cb4096.cascadeTexelSizes[c] - f4096.cascades[c].worldUnitsPerTexel) < 1.0e-6f);
            EXPECT(std::fabs(cb4096.cascadeTexelSizes[c] * 2.0f - cb2048.cascadeTexelSizes[c]) < 1.0e-5f);
        }
        EXPECT(std::fabs(cb4096.cascadeTexelSizes[3] - (1.0f / 4096.0f)) < 1.0e-7f);
        EXPECT(std::fabs(cb4096.cascadeTexelSizes[3] * 2.0f - cb2048.cascadeTexelSizes[3]) < 1.0e-7f);
        EXPECT(std::fabs(cb4096.shadowParams[0] - 0.85f) < 1.0e-5f);
        EXPECT(std::fabs(cb4096.shadowParams[1] - 0.65f) < 1.0e-5f);
        EXPECT(std::fabs(cb4096.shadowParams[2] - 1.5f) < 1.0e-5f);
        EXPECT(std::fabs(cb4096.shadowParams[3] - (1.0f / 4096.0f)) < 1.0e-7f);
        EXPECT(std::fabs(cb4096.shadowParams[3] * 2.0f - cb2048.shadowParams[3]) < 1.0e-7f);
    }

    // 3c. Tight frustum fallback keeps all 3 cascades strictly ascending and non-degenerate.
    {
        const D3DMATRIX tightProj = MakePerspectiveFovLhForTest(1.0471975f, 1.3333333f, 1.0f, 45.0f);
        const CsmFrameData fTight = ComputeCsmCascades(viewA, tightProj, suns[0], cfg);
        EXPECT(fTight.valid);
        EXPECT(fTight.splitDistances[0] > 1.0f);
        EXPECT(fTight.splitDistances[0] < fTight.splitDistances[1]);
        EXPECT(fTight.splitDistances[1] < fTight.splitDistances[2]);
        EXPECT(fTight.splitDistances[2] <= 45.0f + 1.0e-3f);
        EXPECT(fTight.cascades[0].worldUnitsPerTexel > 0.0f);
        EXPECT(fTight.cascades[1].worldUnitsPerTexel > 0.0f);
        EXPECT(fTight.cascades[2].worldUnitsPerTexel > 0.0f);
    }

    // 4. Extended light-space near plane captures tall off-frustum casters behind camera toward sun.
    {
        const D3DVECTOR sunDown{0.0f, -1.0f, 0.0f};
        const CsmFrameData frame = ComputeCsmCascades(viewA, projA, sunDown, cfg, 120.0f);
        EXPECT(frame.valid);
        // Point (0, 100, 0) is far above camera frustum (y=100 vs eye y=20) toward the sun.
        // Check against Cascade 1 (camera center is at depth ~32, squarely inside C1 [14.4..55]).
        const D3DMATRIX& lvp = frame.cascades[1].lightViewProj;
        const float lx = 0.0f * lvp.m[0][0] + 100.0f * lvp.m[1][0] + 0.0f * lvp.m[2][0] + lvp.m[3][0];
        const float ly = 0.0f * lvp.m[0][1] + 100.0f * lvp.m[1][1] + 0.0f * lvp.m[2][1] + lvp.m[3][1];
        const float lz = 0.0f * lvp.m[0][2] + 100.0f * lvp.m[1][2] + 0.0f * lvp.m[2][2] + lvp.m[3][2];
        EXPECT(lx >= -1.0f && lx <= 1.0f);
        EXPECT(ly >= -1.0f && ly <= 1.0f);
        EXPECT(lz >= 0.0f && lz <= 1.0f);
    }

    // 5. Texel snapping eliminates sub-texel shimmer on all 3 cascades when camera pans.
    {
        const D3DVECTOR sunAngled{0.4f, -0.85f, 0.33f};
        const D3DMATRIX viewPanned = MakeLookAtLhForTest(0.37f, 20.0f, -24.71f, 0.37f, 0.0f, 0.29f, 0.0f, 1.0f, 0.0f);
        const CsmFrameData f1 = ComputeCsmCascades(viewA, projA, sunAngled, cfg);
        const CsmFrameData f2 = ComputeCsmCascades(viewPanned, projA, sunAngled, cfg);
        EXPECT(f1.valid && f2.valid);

        auto projectToTexel = [&](const CsmCascade& cas, float wx, float wy, float wz, float& outTx, float& outTy) {
            const D3DMATRIX& m = cas.lightViewProj;
            const float ndcX = wx * m.m[0][0] + wy * m.m[1][0] + wz * m.m[2][0] + m.m[3][0];
            const float ndcY = wx * m.m[0][1] + wy * m.m[1][1] + wz * m.m[2][1] + m.m[3][1];
            outTx = (ndcX * 0.5f + 0.5f) * static_cast<float>(cfg.resolution);
            outTy = (-ndcY * 0.5f + 0.5f) * static_cast<float>(cfg.resolution);
        };

        for (uint32_t c = 0u; c < kCsmCascadeCount; ++c) {
            EXPECT(std::fabs(f1.cascades[c].worldUnitsPerTexel - f2.cascades[c].worldUnitsPerTexel) < 1.0e-5f);
            float tx1 = 0.0f, ty1 = 0.0f, tx2 = 0.0f, ty2 = 0.0f;
            projectToTexel(f1.cascades[c], 3.0f, 0.0f, 2.0f, tx1, ty1);
            projectToTexel(f2.cascades[c], 3.0f, 0.0f, 2.0f, tx2, ty2);
            const float dx = tx2 - tx1;
            const float dy = ty2 - ty1;
            EXPECT(std::fabs(dx - std::round(dx)) < 1.0e-3f);
            EXPECT(std::fabs(dy - std::round(dy)) < 1.0e-3f);
        }
    }

    // 6. Degenerate sun direction returns invalid frame.
    const CsmFrameData invalidSun = ComputeCsmCascades(viewA, projA, D3DVECTOR{0.0f, 0.0f, 0.0f}, cfg);
    EXPECT(!invalidSun.valid);
}

// ---------------------------------------------------------------------------
// Slice 3 Task 2 (S2-08): Headless WARP D3D11 CSM, Foliage, Blob Bypass & RTT
// ---------------------------------------------------------------------------

void TestD3D11WarpCsmRecorderAndShadowPass() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    const int64_t baselineDevs = Dx7Direct3DDevice::GetLiveDeviceCount();
    const int64_t baselineSurfs = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineVbs = Dx7VertexBuffer::GetLiveVertexBufferCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    ResetBridgeState();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
    D3D11BackendOptions warpOpts{};
    warpOpts.forceWarp = true;
    warpOpts.debugLayer = false;
    warpOpts.overrideVSync = true;
    warpOpts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(warpOpts);

    IDirect3D7* d3d = nullptr;
    EXPECT(dd7->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

    auto createSurface = [&](uint32_t w, uint32_t h, DWORD caps, PixelFormat fmt) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 sd{};
        sd.dwSize = sizeof(sd);
        sd.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        sd.ddsCaps.dwCaps = caps;
        sd.dwWidth = w;
        sd.dwHeight = h;
        sd.ddpfPixelFormat = MakePixelFormat(fmt);
        IDirectDrawSurface7* surf = nullptr;
        EXPECT(dd7->CreateSurface(&sd, &surf, nullptr) == kDD_OK);
        return surf;
    };

    auto fillSolidArgb = [](IDirectDrawSurface7* surf, uint32_t argb) {
        DDSURFACEDESC2 ld{};
        ld.dwSize = sizeof(ld);
        EXPECT(surf->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
        for (DWORD y = 0u; y < ld.dwHeight; ++y) {
            auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
            for (DWORD x = 0u; x < ld.dwWidth; ++x) {
                row[x] = argb;
            }
        }
        EXPECT(surf->Unlock(nullptr) == kDD_OK);
    };

    constexpr uint32_t kW = 128u;
    constexpr uint32_t kH = 128u;

    IDirectDrawSurface7* mainRt = createSurface(kW, kH, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainZ = createSurface(kW, kH, kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY, PixelFormat::Z24);
    if (mainRt && mainZ) {
        EXPECT(mainRt->AddAttachedSurface(mainZ) == kDD_OK);
    }

    IDirect3DDevice7* dev = nullptr;
    if (d3d && mainRt) {
        EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRt, &dev) == kD3D_OK);
    }

    D3D11Backend* backend = ddImpl->GetD3D11Backend();
    Dx7Direct3DDevice* devImpl = Dx7Direct3DDevice::FromInterface(dev);
    EXPECT(backend != nullptr && backend->AreShadowShadersReady() && devImpl != nullptr);

    if (dev && devImpl && backend && mainRt) {
        ShadowsConfig shadowCfg{};
        shadowCfg.enabled = true;
        shadowCfg.resolution = 1024u;
        shadowCfg.cascade0Distance = 18.0f;
        shadowCfg.cascade1Distance = 55.0f;
        shadowCfg.cascade2Distance = 135.0f;
        shadowCfg.softness = 0.65f;
        shadowCfg.strength = 0.85f;
        shadowCfg.skipStockShadowRtt = true;
        backend->SetShadowsConfigOverride(true, shadowCfg);

        auto readSurfacePx = [&](IDirectDrawSurface7* surf, uint32_t px, uint32_t py, uint8_t outRgba[4]) -> bool {
            std::vector<uint8_t> rb;
            uint32_t rw = 0u, rh = 0u;
            Dx7Surface* impl = Dx7Surface::FromInterface(surf);
            if (!impl || !impl->GetGpuTexture()) return false;
            if (!backend->ReadbackTexture2D(impl->GetGpuTexture(), 0u, rb, rw, rh)) return false;
            if (px >= rw || py >= rh) return false;
            std::memcpy(outRgba, &rb[(py * rw + px) * 4u], 4u);
            return true;
        };

        // Top-down tilted camera looking at (0, 0, 0) from (0, 20, -16).
        const D3DMATRIX camView = MakeLookAtLhForTest(0.0f, 20.0f, -16.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
        const D3DMATRIX camProj = MakePerspectiveFovLhForTest(1.0471975f, 1.0f, 1.0f, 300.0f);
        const D3DMATRIX camVP = MultiplyD3DMatrix(camView, camProj);
        const D3DMATRIX idMat = MakeIdentityD3DMatrix();

        // Helper to project a world point onto pixel coordinates in mainRt (kW x kH).
        auto worldToMainPixel = [&](float wx, float wy, float wz, uint32_t& outX, uint32_t& outY) {
            const float cx = wx * camVP.m[0][0] + wy * camVP.m[1][0] + wz * camVP.m[2][0] + camVP.m[3][0];
            const float cy = wx * camVP.m[0][1] + wy * camVP.m[1][1] + wz * camVP.m[2][1] + camVP.m[3][1];
            const float cw = wx * camVP.m[0][3] + wy * camVP.m[1][3] + wz * camVP.m[2][3] + camVP.m[3][3];
            const float ndcX = cx / cw;
            const float ndcY = cy / cw;
            outX = static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * static_cast<float>(kW), 0.0f, static_cast<float>(kW - 1u)));
            outY = static_cast<uint32_t>(std::clamp((0.5f - ndcY * 0.5f) * static_cast<float>(kH), 0.0f, static_cast<float>(kH - 1u)));
        };

        // Angled directional sun shining down and toward +X: (0.7071, -0.7071, 0).
        // A caster at (x, y=4, z) casts its shadow cleanly onto ground y=0 at (x + 4, 0, z)!
        D3DLIGHT7 sunLight{};
        sunLight.dltType = kD3DLIGHT_DIRECTIONAL;
        sunLight.dcvDiffuse = {1.0f, 1.0f, 1.0f, 1.0f};
        sunLight.dcvAmbient = {0.2f, 0.2f, 0.2f, 1.0f};
        sunLight.dvDirection = {0.70710678f, -0.70710678f, 0.0f};

        D3DMATERIAL7 whiteMat{};
        whiteMat.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
        whiteMat.ambient = {1.0f, 1.0f, 1.0f, 1.0f};

        // Textures: bright terrain base (240,240,240), dark stock Stage-1 blob (32,32,32 -> MODULATE2X = ~60).
        IDirectDrawSurface7* terrainBaseTex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* stockBlobTex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
        // Foliage texture: top half (v < 0.5) opaque white, bottom half (v >= 0.5) transparent (alpha 0).
        IDirectDrawSurface7* foliageTex = createSurface(16u, 16u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);

        if (terrainBaseTex && stockBlobTex && foliageTex) {
            fillSolidArgb(terrainBaseTex, 0xFFF0F0F0u);
            fillSolidArgb(stockBlobTex, 0xFF202020u);
            {
                DDSURFACEDESC2 ld{};
                ld.dwSize = sizeof(ld);
                EXPECT(foliageTex->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
                for (DWORD y = 0u; y < ld.dwHeight; ++y) {
                    auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
                    const uint32_t color = (y < ld.dwHeight / 2u) ? 0xFF20A020u : 0x0020A020u;
                    for (DWORD x = 0u; x < ld.dwWidth; ++x) {
                        row[x] = color;
                    }
                }
                EXPECT(foliageTex->Unlock(nullptr) == kDD_OK);
            }

            // Terrain vertex buffer pair (0x252 -> 0x2C4 ProcessVerticesLink) covering [-14..14] on XZ at y=0.
            struct TerrainVert {
                float x, y, z;
                float nx, ny, nz;
                DWORD diffuse;
                float u0, v0;
                float u1, v1;
            };
            static_assert(sizeof(TerrainVert) == 44, "0x252 stride");

            D3DVERTEXBUFFERDESC srcVbDesc{sizeof(D3DVERTEXBUFFERDESC), 0u, 0x252u, 4u};
            D3DVERTEXBUFFERDESC dstVbDesc{sizeof(D3DVERTEXBUFFERDESC), kD3DVBCAPS_SYSTEMMEMORY, 0x2C4u, 4u};
            IDirect3DVertexBuffer7* terrainSrcVb = nullptr;
            IDirect3DVertexBuffer7* terrainDstVb = nullptr;
            EXPECT(d3d->CreateVertexBuffer(&srcVbDesc, &terrainSrcVb, 0u) == kD3D_OK);
            EXPECT(d3d->CreateVertexBuffer(&dstVbDesc, &terrainDstVb, 0u) == kD3D_OK);

            if (terrainSrcVb && terrainDstVb) {
                void* pSrc = nullptr;
                EXPECT(terrainSrcVb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY, &pSrc, nullptr) == kDD_OK);
                auto* tv = static_cast<TerrainVert*>(pSrc);
                tv[0] = {-14.0f, 0.0f,  14.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f, 0.0f, 0.0f};
                tv[1] = { 14.0f, 0.0f,  14.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f, 1.0f, 0.0f};
                tv[2] = { 14.0f, 0.0f, -14.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 1.0f, 1.0f, 1.0f};
                tv[3] = {-14.0f, 0.0f, -14.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 1.0f, 0.0f, 1.0f};
                EXPECT(terrainSrcVb->Unlock() == kDD_OK);

                const WORD quadIdx[6] = {0u, 1u, 2u, 0u, 2u, 3u};

                struct MeshVert112 {
                    float x, y, z;
                    float nx, ny, nz;
                    float u, v;
                };
                static_assert(sizeof(MeshVert112) == 32, "0x112 stride");

                auto setupSceneCameraAndSun = [&]() {
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, const_cast<D3DMATRIX*>(&camView)) == kD3D_OK);
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, const_cast<D3DMATRIX*>(&camProj)) == kD3D_OK);
                    EXPECT(dev->SetMaterial(&whiteMat) == kD3D_OK);
                    EXPECT(dev->SetLight(0u, &sunLight) == kD3D_OK);
                    EXPECT(dev->LightEnable(0u, TRUE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE) == kD3D_OK);
                };

                auto drawTerrainWithStage1Blob = [&]() {
                    SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
                    EXPECT(terrainDstVb->ProcessVertices(kD3DVOP_TRANSFORM, 0u, 4u, terrainSrcVb, 0u, dev, 0u) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, terrainBaseTex) == kD3D_OK);
                    EXPECT(dev->SetTexture(1u, stockBlobTex) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_TEXCOORDINDEX, 0u) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_MODULATE2X) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG2, kD3DTA_CURRENT) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_TEXCOORDINDEX, 1u) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitiveVB(
                        kD3DPT_TRIANGLELIST, terrainDstVb, 0u, 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                    EXPECT(dev->SetTexture(1u, nullptr) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                    SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
                };

                // --- Test A: Opaque Caster Shadow + Stock Stage-1 Blob Bypass in Mission (Shadows=1) ---
                // Opaque caster at x in [-4, -1], z in [-2, +2], y = 4.0 casts shadow onto ground at x in [0, +3], z in [-2, +2].
                // SkyBox2-like non-ZWrite quad at x in [-9, -6], z in [-2, +2], y = 4.0 must NOT cast shadow onto x in [-5, -2]!
                const MeshVert112 opaqueCaster[4] = {
                    {-4.0f, 4.0f,  2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                    {-1.0f, 4.0f,  2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                    {-1.0f, 4.0f, -2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                    {-4.0f, 4.0f, -2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                };
                const MeshVert112 skyNonCaster[4] = {
                    {-9.0f, 4.0f,  2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                    {-6.0f, 4.0f,  2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                    {-6.0f, 4.0f, -2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                    {-9.0f, 4.0f, -2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                };

                SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
                setupSceneCameraAndSun();
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);

                drawTerrainWithStage1Blob();

                // Draw opaque caster (ZWRITEENABLE=TRUE, ALPHABLENDENABLE=FALSE).
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshVert112*>(opaqueCaster), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);

                // Draw non-ZWrite sky quad (must be excluded from casters).
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshVert112*>(skyNonCaster), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);

                EXPECT(dev->EndScene() == kD3D_OK);

                EXPECT(IsBridgeCsmReady());
                EXPECT(backend->GetCsmResolution() == 1024u);
                EXPECT(backend->GetStats().csmPassesRendered >= 3u);
                EXPECT(backend->GetStats().csmCasterDraws >= 3u); // 1 opaque caster across 3 cascades

                uint32_t pxShadowX = 0u, pxShadowY = 0u;
                uint32_t pxLitX = 0u, pxLitY = 0u;
                uint32_t pxUnderSkyX = 0u, pxUnderSkyY = 0u;
                worldToMainPixel(1.5f, 0.0f, 0.0f, pxShadowX, pxShadowY);
                worldToMainPixel(6.0f, 0.0f, 0.0f, pxLitX, pxLitY);
                worldToMainPixel(-3.5f, 0.0f, 0.0f, pxUnderSkyX, pxUnderSkyY);

                uint8_t pxShadow[4]{}, pxLit[4]{}, pxUnderSky[4]{};
                EXPECT(readSurfacePx(mainRt, pxShadowX, pxShadowY, pxShadow));
                EXPECT(readSurfacePx(mainRt, pxLitX, pxLitY, pxLit));
                EXPECT(readSurfacePx(mainRt, pxUnderSkyX, pxUnderSkyY, pxUnderSky));

                // Lit terrain bypasses Stage 1 dark blob -> stays near base 240!
                EXPECT(pxLit[0] >= 220u && pxLit[1] >= 220u && pxLit[2] >= 220u);
                // Shadowed terrain darkened by default strength=0.85 (~0.422 * 240 = ~101, not black!).
                EXPECT(pxShadow[0] >= 55u && pxShadow[0] <= 125u);
                EXPECT(static_cast<int>(pxLit[0]) - static_cast<int>(pxShadow[0]) >= 90);
                // Ground where skyNonCaster's shadow would have landed stays lit!
                EXPECT(pxUnderSky[0] >= 210u);

                // Verify zero arena reallocation churn on a second identical frame.
                const size_t arenaCapAfterFrame1 = devImpl->GetRecordedArenaCapacity();
                EXPECT(arenaCapAfterFrame1 > 0u);
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                drawTerrainWithStage1Blob();
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshVert112*>(opaqueCaster), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);
                EXPECT(devImpl->GetRecordedArenaCapacity() == arenaCapAfterFrame1);

                // --- Test B: Alpha-Tested Foliage Caster Shadow (opaque half casts, transparent half does not) ---
                // Foliage quad at x in [-4, -1], z in [-4, +4], y = 4.0:
                //   v in [0, 0.5] (z in [0, +4]) is OPAQUE -> casts shadow onto terrain (x=1.5, z=+2.0)
                //   v in [0.5, 1] (z in [-4, 0]) is TRANSPARENT (alpha=0) -> discarded, terrain (x=1.5, z=-2.0) stays LIT!
                const MeshVert112 foliageCaster[4] = {
                    {-4.0f, 4.0f,  4.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                    {-1.0f, 4.0f,  4.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                    {-1.0f, 4.0f, -4.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                    {-4.0f, 4.0f, -4.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                };

                setupSceneCameraAndSun();
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);

                drawTerrainWithStage1Blob();

                EXPECT(dev->SetTexture(0u, foliageTex) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAOP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHAFUNC, kD3DCMP_GREATER) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHAREF, 128u) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshVert112*>(foliageCaster), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                uint32_t pxFolOpaqueX = 0u, pxFolOpaqueY = 0u;
                uint32_t pxFolAlphaX = 0u, pxFolAlphaY = 0u;
                worldToMainPixel(1.5f, 0.0f, 2.0f, pxFolOpaqueX, pxFolOpaqueY);
                worldToMainPixel(1.5f, 0.0f, -2.0f, pxFolAlphaX, pxFolAlphaY);

                uint8_t pxFolOpaque[4]{}, pxFolAlpha[4]{};
                EXPECT(readSurfacePx(mainRt, pxFolOpaqueX, pxFolOpaqueY, pxFolOpaque));
                EXPECT(readSurfacePx(mainRt, pxFolAlphaX, pxFolAlphaY, pxFolAlpha));
                EXPECT(pxFolOpaque[0] >= 55u && pxFolOpaque[0] <= 125u); // Shadowed under opaque foliage half
                EXPECT(pxFolAlpha[0] >= 220u);                           // Lit under alpha-discarded foliage half

                // --- Test C: 3D Object Receiver Receives Shadows Cleanly ---
                // Flat white 3D receiver mesh (FVF 0x112, NOT terrain) at y = 0.5 spanning x in [0..6], z in [-2..2].
                // Opaque caster at x in [-3.5, -0.5], y = 4.5 casts shadow onto receiver at x in [0.5, 3.5], leaving x=5.0 lit.
                const MeshVert112 receiverObj[4] = {
                    {0.0f, 0.5f,  2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                    {6.0f, 0.5f,  2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                    {6.0f, 0.5f, -2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                    {0.0f, 0.5f, -2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                };
                const MeshVert112 objCaster[4] = {
                    {-3.5f, 4.5f,  2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                    {-0.5f, 4.5f,  2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                    {-0.5f, 4.5f, -2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                    {-3.5f, 4.5f, -2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                };

                setupSceneCameraAndSun();
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshVert112*>(receiverObj), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshVert112*>(objCaster), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                uint32_t pxObjShadX = 0u, pxObjShadY = 0u;
                uint32_t pxObjLitX = 0u, pxObjLitY = 0u;
                worldToMainPixel(2.0f, 0.5f, 0.0f, pxObjShadX, pxObjShadY);
                worldToMainPixel(5.0f, 0.5f, 0.0f, pxObjLitX, pxObjLitY);
                uint8_t pxObjShad[4]{}, pxObjLit[4]{};
                EXPECT(readSurfacePx(mainRt, pxObjShadX, pxObjShadY, pxObjShad));
                EXPECT(readSurfacePx(mainRt, pxObjLitX, pxObjLitY, pxObjLit));
                EXPECT(pxObjLit[0] >= 230u);
                EXPECT(pxObjShad[0] >= 60u && pxObjShad[0] <= 135u);

                // --- Test D: Bunker & Shadows=0 Preserve Stock Stage-1 MODULATE2X Blobs ---
                SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));
                setupSceneCameraAndSun();
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                drawTerrainWithStage1Blob();
                EXPECT(dev->EndScene() == kD3D_OK);

                EXPECT(!IsBridgeCsmReady());
                uint8_t pxBunker[4]{};
                EXPECT(readSurfacePx(mainRt, pxLitX, pxLitY, pxBunker));
                // Stock Stage 1 MODULATE2X with 0x202020 darkens 240 -> ~60 (2 * (32/255) * (240/255) * 255 = 60).
                EXPECT(pxBunker[0] >= 45u && pxBunker[0] <= 75u);

                // Mission with Shadows=0 also preserves stock Stage-1 blob!
                SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
                shadowCfg.enabled = false;
                backend->SetShadowsConfigOverride(true, shadowCfg);
                setupSceneCameraAndSun();
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                drawTerrainWithStage1Blob();
                EXPECT(dev->EndScene() == kD3D_OK);

                EXPECT(!IsBridgeCsmReady());
                uint8_t pxShadowsOff[4]{};
                EXPECT(readSurfacePx(mainRt, pxLitX, pxLitY, pxShadowsOff));
                EXPECT(pxShadowsOff[0] >= 45u && pxShadowsOff[0] <= 75u);

                // Re-enable Shadows=1 for Test E.
                shadowCfg.enabled = true;
                backend->SetShadowsConfigOverride(true, shadowCfg);

                // --- Test E: Mid-Scene SetRenderTarget Flush, RTT Isolation & f6 Texture Snapshot Lifetime ---
                IDirectDrawSurface7* rttTex = createSurface(
                    64u, 64u, kDDSCAPS_TEXTURE | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY, PixelFormat::A8R8G8B8);
                IDirectDrawSurface7* rttZ = createSurface(
                    64u, 64u, kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY, PixelFormat::Z16);
                IDirectDrawSurface7* transientGreenTex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);

                if (rttTex && rttZ && transientGreenTex) {
                    EXPECT(rttTex->AddAttachedSurface(rttZ) == kDD_OK);
                    fillSolidArgb(transientGreenTex, 0xFF00E040u); // Vivid green

                    struct V144 { float x, y, z, rhw; DWORD diff; float u, v; };
                    const V144 hudQuad[4] = {
                        {0.0f,  0.0f,  0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
                        {32.0f, 0.0f,  0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
                        {32.0f, 32.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
                        {0.0f,  32.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
                    };

                    const uint64_t flushesBefore = devImpl->GetMidSceneFlushCount();
                    setupSceneCameraAndSun();
                    EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                    EXPECT(dev->BeginScene() == kD3D_OK);

                    // Draw terrain + opaque caster, plus a textured HUD quad whose texture is released BEFORE flush (f6!).
                    drawTerrainWithStage1Blob();
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshVert112*>(opaqueCaster), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);

                    EXPECT(dev->SetTexture(0u, transientGreenTex) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST, 0x144u, const_cast<V144*>(hudQuad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);

                    // Unbind and drop our last external ref while draw is still queued in the per-frame arena!
                    EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                    EXPECT(transientGreenTex->Release() > 0u); // Still held alive by recorded snapTextures[0]!
                    transientGreenTex = nullptr;

                    // Switch to RTT mid-scene: must flush queued mainRt draws cleanly first!
                    EXPECT(dev->SetRenderTarget(rttTex, 0u) == kD3D_OK);
                    EXPECT(devImpl->GetMidSceneFlushCount() == flushesBefore + 1u);

                    // Overwrite light 0 and VIEW while on RTT (must NOT corrupt captured main-scene sun/camera!).
                    D3DLIGHT7 rttBogusLight = sunLight;
                    rttBogusLight.dvDirection = {0.0f, 0.0f, 1.0f};
                    EXPECT(dev->SetLight(0u, &rttBogusLight) == kD3D_OK);
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                    EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF102030u, 1.0f, 0u) == kD3D_OK);

                    struct V042 { float x, y, z; DWORD diff; };
                    const V042 rttQuad[4] = {
                        {-0.5f,  0.5f, 0.5f, 0xFFFF00FFu},
                        { 0.5f,  0.5f, 0.5f, 0xFFFF00FFu},
                        { 0.5f, -0.5f, 0.5f, 0xFFFF00FFu},
                        {-0.5f, -0.5f, 0.5f, 0xFFFF00FFu},
                    };
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST, 0x042u, const_cast<V042*>(rttQuad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);

                    // Restore mainRt and finish scene.
                    EXPECT(dev->SetRenderTarget(mainRt, 0u) == kD3D_OK);
                    EXPECT(dev->EndScene() == kD3D_OK);

                    // Verify f6 snapshotted HUD quad rendered exact green on mainRt!
                    uint8_t pxHud[4]{};
                    EXPECT(readSurfacePx(mainRt, 16u, 16u, pxHud));
                    EXPECT(PixelNear(pxHud, 0u, 224u, 64u, 255u, 4u));

                    // Verify RTT rendered exact magenta center + teal corner, completely untouched by CSM!
                    uint8_t pxRttCenter[4]{}, pxRttCorner[4]{};
                    EXPECT(readSurfacePx(rttTex, 32u, 32u, pxRttCenter));
                    EXPECT(readSurfacePx(rttTex, 4u, 4u, pxRttCorner));
                    EXPECT(PixelNear(pxRttCenter, 255u, 0u, 255u, 255u, 4u));
                    EXPECT(PixelNear(pxRttCorner, 16u, 32u, 48u, 255u, 4u));

                    // Verify separate RTT BeginScene..EndScene does NOT clobber main-scene IsBridgeCsmReady()!
                    EXPECT(IsBridgeCsmReady());
                    EXPECT(dev->SetRenderTarget(rttTex, 0u) == kD3D_OK);
                    EXPECT(dev->BeginScene() == kD3D_OK);
                    EXPECT(dev->EndScene() == kD3D_OK);
                    EXPECT(IsBridgeCsmReady());
                    EXPECT(dev->SetRenderTarget(mainRt, 0u) == kD3D_OK);
                }

                if (transientGreenTex) transientGreenTex->Release();
                if (rttZ) rttZ->Release();
                if (rttTex) rttTex->Release();

                // --- Test G: Live soa.exe RenderFrame (0x624B80) + ScopedSceneMode Lifecycle ---
                // Mirrors exact live call order:
                //   Unknown -> Clear -> BeginScene -> Push(Mission) -> terrain+caster -> Pop(Unknown)
                //   -> post-Mission overlay [app+0x23C] -> EndScene (under Unknown!)
                //   -> Frame 2: Unknown -> Clear -> BeginScene -> Push(Mission) -> ShouldSkipStockShadowRtt()==true
                //   -> Frame 3: Unknown -> Clear -> BeginScene -> Push(Bunker) -> Pop(Unknown) -> EndScene -> csmReady==false
                {
                    ResetBridgeState();
                    SetBridgeShadowConfigOverrideForTest(true, true);
                    shadowCfg.enabled = true;
                    shadowCfg.skipStockShadowRtt = true;
                    backend->SetShadowsConfigOverride(true, shadowCfg);

                    // Frame 1: BeginScene under Unknown, Scoped Mission draws, post-Mission overlay under Unknown, EndScene under Unknown.
                    EXPECT(GetBridgeSceneMode() == SceneMode::Unknown);
                    EXPECT(!IsBridgeCsmReady());
                    setupSceneCameraAndSun();
                    EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                    EXPECT(dev->BeginScene() == kD3D_OK);

                    // Enter HookedMissionRender scope.
                    SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
                    EXPECT(!ShouldSkipStockShadowRtt()); // Frame 1: CSM not ready yet
                    drawTerrainWithStage1Blob();
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshVert112*>(opaqueCaster), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    // Exit HookedMissionRender scope BEFORE post-Mission overlay and EndScene!
                    SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Unknown));

                    // Post-Mission [app+0x23C] 2D overlay drawn at (0..32, 0..32) under SceneMode::Unknown
                    // MUST queue after Mission draws and appear ON TOP of the replayed Mission scene!
                    struct V044 { float x, y, z, rhw; DWORD diff; };
                    const V044 postOverlay[4] = {
                        {0.0f,  0.0f,  0.1f, 1.0f, 0xFF00F0F0u},
                        {32.0f, 0.0f,  0.1f, 1.0f, 0xFF00F0F0u},
                        {32.0f, 32.0f, 0.1f, 1.0f, 0xFF00F0F0u},
                        {0.0f,  32.0f, 0.1f, 1.0f, 0xFF00F0F0u},
                    };
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST, 0x044u, const_cast<V044*>(postOverlay), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE) == kD3D_OK);

                    // EndScene runs under SceneMode::Unknown!
                    EXPECT(GetBridgeSceneMode() == SceneMode::Unknown);
                    EXPECT(dev->EndScene() == kD3D_OK);

                    EXPECT(IsBridgeCsmReady());
                    uint8_t pxF1Lit[4]{}, pxF1Shad[4]{}, pxF1Overlay[4]{};
                    EXPECT(readSurfacePx(mainRt, pxLitX, pxLitY, pxF1Lit));
                    EXPECT(readSurfacePx(mainRt, pxShadowX, pxShadowY, pxF1Shad));
                    EXPECT(readSurfacePx(mainRt, 16u, 16u, pxF1Overlay));
                    EXPECT(pxF1Lit[0] >= 220u);                        // Stage-1 blob bypassed in Mission!
                    EXPECT(pxF1Shad[0] >= 55u && pxF1Shad[0] <= 125u); // Opaque caster shadow active!
                    EXPECT(PixelNear(pxF1Overlay, 0u, 240u, 240u, 255u, 4u)); // Post-Mission overlay stayed on top!

                    // Frame 2: BeginScene under Unknown MUST preserve csmReady so StockShadowRttGen skips on Frame 2..N!
                    EXPECT(GetBridgeSceneMode() == SceneMode::Unknown);
                    setupSceneCameraAndSun();
                    EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                    EXPECT(dev->BeginScene() == kD3D_OK);
                    EXPECT(IsBridgeCsmReady());

                    SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
                    EXPECT(ShouldSkipStockShadowRtt()); // 0x66DD40 skip MUST be true on Frame 2!
                    drawTerrainWithStage1Blob();
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshVert112*>(opaqueCaster), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Unknown));
                    EXPECT(dev->EndScene() == kD3D_OK);
                    EXPECT(IsBridgeCsmReady());

                    // Frame 3: Scoped Bunker frame under Unknown BeginScene/EndScene clears csmReady and preserves Stage-1 blob!
                    setupSceneCameraAndSun();
                    EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                    EXPECT(dev->BeginScene() == kD3D_OK);
                    SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));
                    EXPECT(!ShouldSkipStockShadowRtt());
                    drawTerrainWithStage1Blob();
                    SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Unknown));
                    EXPECT(dev->EndScene() == kD3D_OK);

                    EXPECT(!IsBridgeCsmReady());
                    uint8_t pxF3Bunker[4]{};
                    EXPECT(readSurfacePx(mainRt, pxLitX, pxLitY, pxF3Bunker));
                    EXPECT(pxF3Bunker[0] >= 45u && pxF3Bunker[0] <= 75u); // Stock Stage-1 blob preserved!

                    ClearBridgeShadowConfigOverrideForTest();
                }

                // --- Test H (S2-14): 3-Cascade Depth Zones (C0 < 18, C1 18..55, C2 55..135) & Clean Fade-Out Past C2 ---
                // Straight-down camera at exact height H above y=0 ground gives exact viewDepth = H at screen center.
                // Sun (0.7071, -0.7071, 0) casts shadow from a hovering caster at y=casterY, x in [-2*casterY, -0.5*casterY]
                // directly onto ground center (0, 0, 0) without occluding the camera-to-center ray, leaving (+litX, 0, 0) lit.
                {
                    ResetBridgeState();
                    SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
                    SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));

                    ShadowsConfig csm3Cfg{};
                    csm3Cfg.enabled = true;
                    csm3Cfg.resolution = 1024u;
                    csm3Cfg.cascade0Distance = 18.0f;
                    csm3Cfg.cascade1Distance = 55.0f;
                    csm3Cfg.cascade2Distance = 135.0f;
                    csm3Cfg.softness = 0.65f;
                    csm3Cfg.strength = 0.85f;
                    backend->SetShadowsConfigOverride(true, csm3Cfg);

                    TerrainConfig noDetail{};
                    noDetail.microDetail = false;
                    backend->SetTerrainConfigOverride(true, noDetail);

                    const D3DMATRIX wideProj = MakePerspectiveFovLhForTest(1.0471975f, 1.0f, 1.0f, 400.0f);

                    auto renderDepthZone = [&](float camHeight, float casterY, float litWorldX, uint8_t outCenter[4], uint8_t outLit[4]) {
                        const D3DMATRIX topView = MakeLookAtLhForTest(0.0f, camHeight, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
                        const D3DMATRIX vp = MultiplyD3DMatrix(topView, wideProj);

                        const float groundHalf = std::max(80.0f, camHeight * 1.2f);
                        const MeshVert112 groundQuad[4] = {
                            {-groundHalf, 0.0f,  groundHalf, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                            { groundHalf, 0.0f,  groundHalf, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                            { groundHalf, 0.0f, -groundHalf, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                            {-groundHalf, 0.0f, -groundHalf, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                        };

                        // Caster at x in [-1.8*casterY, -0.5*casterY] casts shadow onto x in [-0.8*casterY, +0.5*casterY],
                        // covering (0, 0, 0) cleanly while staying strictly to the left of the camera ray to (0, 0, 0).
                        const float cMinX = -1.8f * casterY;
                        const float cMaxX = -0.5f * casterY;
                        const float cHalfZ = 0.8f * casterY;
                        const MeshVert112 zoneCaster[4] = {
                            {cMinX, casterY,  cHalfZ, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                            {cMaxX, casterY,  cHalfZ, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                            {cMaxX, casterY, -cHalfZ, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                            {cMinX, casterY, -cHalfZ, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                        };

                        EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                        EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, const_cast<D3DMATRIX*>(&topView)) == kD3D_OK);
                        EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, const_cast<D3DMATRIX*>(&wideProj)) == kD3D_OK);
                        EXPECT(dev->SetMaterial(&whiteMat) == kD3D_OK);
                        EXPECT(dev->SetLight(0u, &sunLight) == kD3D_OK);
                        EXPECT(dev->LightEnable(0u, TRUE) == kD3D_OK);
                        EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
                        EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE) == kD3D_OK);
                        EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);
                        EXPECT(dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE) == kD3D_OK);
                        EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                        EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                        EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE) == kD3D_OK);

                        EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                        EXPECT(dev->BeginScene() == kD3D_OK);

                        // Ground drawn with bright base texture (240, 240, 240).
                        EXPECT(dev->SetTexture(0u, terrainBaseTex) == kD3D_OK);
                        EXPECT(dev->SetTexture(1u, nullptr) == kD3D_OK);
                        EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                        EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                        EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                        EXPECT(dev->DrawIndexedPrimitive(
                            kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshVert112*>(groundQuad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);

                        // Opaque caster.
                        EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                        EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                        EXPECT(dev->DrawIndexedPrimitive(
                            kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshVert112*>(zoneCaster), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);

                        EXPECT(dev->EndScene() == kD3D_OK);

                        auto projToPx = [&](float wx, float wz, uint32_t& ox, uint32_t& oy) {
                            const float cx = wx * vp.m[0][0] + wz * vp.m[2][0] + vp.m[3][0];
                            const float cy = wx * vp.m[0][1] + wz * vp.m[2][1] + vp.m[3][1];
                            const float cw = wx * vp.m[0][3] + wz * vp.m[2][3] + vp.m[3][3];
                            const float nx = cx / cw;
                            const float ny = cy / cw;
                            ox = static_cast<uint32_t>(std::clamp((nx * 0.5f + 0.5f) * static_cast<float>(kW), 0.0f, static_cast<float>(kW - 1u)));
                            oy = static_cast<uint32_t>(std::clamp((0.5f - ny * 0.5f) * static_cast<float>(kH), 0.0f, static_cast<float>(kH - 1u)));
                        };

                        uint32_t cxPx = 0u, cyPx = 0u, lxPx = 0u, lyPx = 0u;
                        projToPx(0.0f, 0.0f, cxPx, cyPx);
                        projToPx(litWorldX, 0.0f, lxPx, lyPx);
                        EXPECT(readSurfacePx(mainRt, cxPx, cyPx, outCenter));
                        EXPECT(readSurfacePx(mainRt, lxPx, lyPx, outLit));
                    };

                    // 1. Cascade 0 (< 18): viewDepth = 10.0
                    uint8_t pxC0Shad[4]{}, pxC0Lit[4]{};
                    renderDepthZone(10.0f, 3.0f, 3.0f, pxC0Shad, pxC0Lit);
                    EXPECT(pxC0Lit[0] >= 225u);
                    EXPECT(pxC0Shad[0] >= 75u && pxC0Shad[0] <= 125u);

                    // 2. C0 -> C1 blend band ([15.3 .. 18.0]): viewDepth = 16.65
                    uint8_t pxB01Shad[4]{}, pxB01Lit[4]{};
                    renderDepthZone(16.65f, 4.5f, 5.0f, pxB01Shad, pxB01Lit);
                    EXPECT(pxB01Lit[0] >= 225u);
                    EXPECT(pxB01Shad[0] >= 75u && pxB01Shad[0] <= 125u);

                    // 3. Cascade 1 (18 .. 55): viewDepth = 35.0
                    uint8_t pxC1Shad[4]{}, pxC1Lit[4]{};
                    renderDepthZone(35.0f, 8.0f, 10.0f, pxC1Shad, pxC1Lit);
                    EXPECT(pxC1Lit[0] >= 225u);
                    EXPECT(pxC1Shad[0] >= 75u && pxC1Shad[0] <= 125u);

                    // 4. C1 -> C2 blend band ([46.75 .. 55.0]): viewDepth = 50.875
                    uint8_t pxB12Shad[4]{}, pxB12Lit[4]{};
                    renderDepthZone(50.875f, 12.0f, 15.0f, pxB12Shad, pxB12Lit);
                    EXPECT(pxB12Lit[0] >= 225u);
                    EXPECT(pxB12Shad[0] >= 75u && pxB12Shad[0] <= 125u);

                    // 5. Cascade 2 (55 .. 135, before fadeStart=118.8): viewDepth = 90.0
                    uint8_t pxC2Shad[4]{}, pxC2Lit[4]{};
                    renderDepthZone(90.0f, 18.0f, 25.0f, pxC2Shad, pxC2Lit);
                    EXPECT(pxC2Lit[0] >= 225u);
                    EXPECT(pxC2Shad[0] >= 75u && pxC2Shad[0] <= 125u);

                    // 6. Cascade 2 fade-out band ([118.8 .. 135.0]): viewDepth = 127.0 (~50% faded)
                    uint8_t pxFadeShad[4]{}, pxFadeLit[4]{};
                    renderDepthZone(127.0f, 22.0f, 35.0f, pxFadeShad, pxFadeLit);
                    EXPECT(pxFadeLit[0] >= 225u);
                    EXPECT(static_cast<int>(pxFadeShad[0]) >= static_cast<int>(pxC2Shad[0]) + 40);
                    EXPECT(static_cast<int>(pxFadeShad[0]) <= static_cast<int>(pxFadeLit[0]) - 40);

                    // 7. Past Cascade 2 (> 135.0): viewDepth = 150.0 -> 100% cleanly faded out to lit!
                    uint8_t pxPastC2[4]{}, pxPastC2Lit[4]{};
                    renderDepthZone(150.0f, 24.0f, 40.0f, pxPastC2, pxPastC2Lit);
                    EXPECT(pxPastC2Lit[0] >= 225u);
                    EXPECT(pxPastC2[0] >= 225u);
                    EXPECT(std::abs(static_cast<int>(pxPastC2[0]) - static_cast<int>(pxPastC2Lit[0])) <= 4);

                    backend->SetTerrainConfigOverride(false, TerrainConfig{});
                }
            }

            if (terrainDstVb) terrainDstVb->Release();
            if (terrainSrcVb) terrainSrcVb->Release();
        }

        if (foliageTex) foliageTex->Release();
        if (stockBlobTex) stockBlobTex->Release();
        if (terrainBaseTex) terrainBaseTex->Release();
    }

    if (dev) EXPECT(dev->Release() == 0u);
    EXPECT(!IsBridgeCsmReady());
    if (mainZ) mainZ->Release();
    if (mainRt) mainRt->Release();
    if (d3d) d3d->Release();
    dd7->Release();

    ResetBridgeState();

    EXPECT(Dx7Direct3DDevice::GetLiveDeviceCount() == baselineDevs);
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurfs);
    EXPECT(Dx7VertexBuffer::GetLiveVertexBufferCount() == baselineVbs);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);

    // --- Test F: Standalone D3D11Backend 3-Slice CSM Resource Allocation & Zero-RefCount Teardown ---
    {
        D3D11Backend csmBackend;
        D3D11BackendOptions opts{};
        opts.forceWarp = true;
        opts.debugLayer = false;
        opts.overrideVSync = true;
        opts.vsyncValue = false;
        EXPECT(csmBackend.Initialize(opts));
        EXPECT(csmBackend.AreShadowShadersReady());
        EXPECT(csmBackend.EnsureCsmResources(4096u));
        EXPECT(csmBackend.GetCsmResolution() == 4096u);
        ID3D11ShaderResourceView* csmSrv = csmBackend.GetCsmSrv();
        EXPECT(csmSrv != nullptr);
        if (csmSrv != nullptr) {
            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            csmSrv->GetDesc(&srvDesc);
            EXPECT(srvDesc.Format == DXGI_FORMAT_R32_FLOAT);
            EXPECT(srvDesc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY);
            EXPECT(srvDesc.Texture2DArray.FirstArraySlice == 0u);
            EXPECT(srvDesc.Texture2DArray.ArraySize == 3u);

            ID3D11Resource* res = nullptr;
            csmSrv->GetResource(&res);
            EXPECT(res != nullptr);
            if (res != nullptr) {
                ID3D11Texture2D* tex = nullptr;
                EXPECT(SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex))));
                if (tex != nullptr) {
                    D3D11_TEXTURE2D_DESC texDesc{};
                    tex->GetDesc(&texDesc);
                    EXPECT(texDesc.Width == 4096u);
                    EXPECT(texDesc.Height == 4096u);
                    EXPECT(texDesc.ArraySize == 3u);
                    EXPECT(texDesc.Format == DXGI_FORMAT_R32_TYPELESS);
                    tex->Release();
                }
                res->Release();
            }
        }
        EXPECT(csmBackend.BeginCsmCascadePass(0u, 4096u));
        csmBackend.EndCsmCascadePass();
        EXPECT(csmBackend.BeginCsmCascadePass(1u, 4096u));
        csmBackend.EndCsmCascadePass();
        EXPECT(csmBackend.BeginCsmCascadePass(2u, 4096u));
        csmBackend.EndCsmCascadePass();
        EXPECT(!csmBackend.BeginCsmCascadePass(3u, 4096u)); // Out-of-range slice rejected
        EXPECT(csmBackend.BeginCsmCascadePass(2u, 2048u)); // Reallocate cleanly to 2048
        EXPECT(csmBackend.GetCsmResolution() == 2048u);
        csmBackend.EndCsmCascadePass();
        EXPECT(csmBackend.BeginCsmCascadePass(2u, 1024u)); // Reallocate cleanly to 1024
        EXPECT(csmBackend.GetCsmResolution() == 1024u);
        csmBackend.EndCsmCascadePass();
        csmBackend.Shutdown();
        EXPECT(csmBackend.GetLastShutdownDeviceRefCount() == 0u);
        EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
    }
}

// ---------------------------------------------------------------------------
// Slice 3 Task 3 (S2-09): World-Space Procedural Terrain Micro-Detail & Follow-up f4
// ---------------------------------------------------------------------------

void TestD3D11WarpTerrainMicroDetailAndFollowupF4() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    const int64_t baselineDevs = Dx7Direct3DDevice::GetLiveDeviceCount();
    const int64_t baselineSurfs = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineVbs = Dx7VertexBuffer::GetLiveVertexBufferCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    ResetBridgeState();

    // Unit-level verification of PopulateCsmTerrainConstants terrain fields & flag gating.
    {
        TerrainConfig tcfg{};
        tcfg.microDetail = true;
        tcfg.microDetailStrength = 0.25f;
        tcfg.microNormalStrength = 0.20f;
        tcfg.microDetailScale = 2.0f;
        tcfg.microDetailFadeStart = 30.0f;
        tcfg.microDetailFadeEnd = 80.0f;

        const float cam[3] = {10.0f, 20.0f, 15.0f};
        const float sun[3] = {0.0f, 3.0f, -4.0f}; // length 5 -> (0, 0.6, -0.8)

        CsmTerrainConstants cb{};
        PopulateCsmTerrainConstants(nullptr, false, true, false, true, cb, &tcfg, cam, sun);
        EXPECT((cb.csmFlags[0] & kCsmFlagIsTerrainDraw) != 0u);
        EXPECT((cb.csmFlags[0] & kCsmFlagMicroDetailEnable) != 0u);
        EXPECT((cb.csmFlags[0] & kCsmFlagActive) == 0u);
        EXPECT(cb.csmFlags[1] == 1u);
        EXPECT(std::fabs(cb.cameraWorldPos[0] - 10.0f) < 1e-5f);
        EXPECT(std::fabs(cb.cameraWorldPos[1] - 20.0f) < 1e-5f);
        EXPECT(std::fabs(cb.cameraWorldPos[2] - 15.0f) < 1e-5f);
        EXPECT(std::fabs(cb.sunDirWorld[1] - 0.6f) < 1e-5f);
        EXPECT(std::fabs(cb.sunDirWorld[2] - (-0.8f)) < 1e-5f);
        EXPECT(std::fabs(cb.terrainParams[0] - 0.25f) < 1e-5f);
        EXPECT(std::fabs(cb.terrainParams[1] - 0.20f) < 1e-5f);
        EXPECT(std::fabs(cb.terrainParams[2] - 2.0f) < 1e-5f);
        EXPECT(std::fabs(cb.terrainFadeParams[0] - 30.0f) < 1e-5f);
        EXPECT(std::fabs(cb.terrainFadeParams[1] - 80.0f) < 1e-5f);

        // 2D transformed or non-terrain or microDetail=false must clear kCsmFlagMicroDetailEnable.
        PopulateCsmTerrainConstants(nullptr, false, true, true, false, cb, &tcfg, cam, sun);
        EXPECT((cb.csmFlags[0] & kCsmFlagMicroDetailEnable) == 0u);
        PopulateCsmTerrainConstants(nullptr, false, false, false, true, cb, &tcfg, cam, sun);
        EXPECT((cb.csmFlags[0] & kCsmFlagMicroDetailEnable) == 0u);
        tcfg.microDetail = false;
        PopulateCsmTerrainConstants(nullptr, false, true, false, true, cb, &tcfg, cam, sun);
        EXPECT((cb.csmFlags[0] & kCsmFlagMicroDetailEnable) == 0u);
    }

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
    D3D11BackendOptions warpOpts{};
    warpOpts.forceWarp = true;
    warpOpts.debugLayer = false;
    warpOpts.overrideVSync = true;
    warpOpts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(warpOpts);

    IDirect3D7* d3d = nullptr;
    EXPECT(dd7->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

    auto createSurface = [&](uint32_t w, uint32_t h, DWORD caps, PixelFormat fmt) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 sd{};
        sd.dwSize = sizeof(sd);
        sd.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        sd.ddsCaps.dwCaps = caps;
        sd.dwWidth = w;
        sd.dwHeight = h;
        sd.ddpfPixelFormat = MakePixelFormat(fmt);
        IDirectDrawSurface7* surf = nullptr;
        EXPECT(dd7->CreateSurface(&sd, &surf, nullptr) == kDD_OK);
        return surf;
    };

    auto fillSolidArgb = [](IDirectDrawSurface7* surf, uint32_t argb) {
        DDSURFACEDESC2 ld{};
        ld.dwSize = sizeof(ld);
        EXPECT(surf->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
        for (DWORD y = 0u; y < ld.dwHeight; ++y) {
            auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
            for (DWORD x = 0u; x < ld.dwWidth; ++x) {
                row[x] = argb;
            }
        }
        EXPECT(surf->Unlock(nullptr) == kDD_OK);
    };

    constexpr uint32_t kW = 128u;
    constexpr uint32_t kH = 128u;

    IDirectDrawSurface7* mainRt = createSurface(kW, kH, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainZ = createSurface(kW, kH, kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY, PixelFormat::Z24);
    if (mainRt && mainZ) {
        EXPECT(mainRt->AddAttachedSurface(mainZ) == kDD_OK);
    }

    IDirect3DDevice7* dev = nullptr;
    if (d3d && mainRt) {
        EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRt, &dev) == kD3D_OK);
    }

    D3D11Backend* backend = ddImpl->GetD3D11Backend();
    EXPECT(backend != nullptr && backend->AreFfpShadersReady());

    if (dev && backend && mainRt) {
        struct RegionStats {
            double mean = 0.0;
            double stddev = 0.0;
            uint8_t minVal = 255u;
            uint8_t maxVal = 0u;
        };

        auto readSurfaceImage = [&](IDirectDrawSurface7* surf, std::vector<uint8_t>& outRgba, uint32_t& outW, uint32_t& outH) -> bool {
            Dx7Surface* impl = Dx7Surface::FromInterface(surf);
            if (!impl || !impl->GetGpuTexture()) return false;
            return backend->ReadbackTexture2D(impl->GetGpuTexture(), 0u, outRgba, outW, outH);
        };

        auto computeChannelStats = [](const std::vector<uint8_t>& rgba, uint32_t w, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t ch) -> RegionStats {
            RegionStats st{};
            double sum = 0.0;
            double sumSq = 0.0;
            uint64_t count = 0u;
            for (uint32_t y = y0; y < y1; ++y) {
                for (uint32_t x = x0; x < x1; ++x) {
                    const uint8_t v = rgba[(y * w + x) * 4u + ch];
                    st.minVal = std::min(st.minVal, v);
                    st.maxVal = std::max(st.maxVal, v);
                    sum += static_cast<double>(v);
                    sumSq += static_cast<double>(v) * static_cast<double>(v);
                    ++count;
                }
            }
            if (count > 0u) {
                st.mean = sum / static_cast<double>(count);
                const double var = std::max(0.0, (sumSq / static_cast<double>(count)) - st.mean * st.mean);
                st.stddev = std::sqrt(var);
            }
            return st;
        };

        auto maxChannelDiff = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, uint32_t w, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) -> uint32_t {
            uint32_t maxDiff = 0u;
            for (uint32_t y = y0; y < y1; ++y) {
                for (uint32_t x = x0; x < x1; ++x) {
                    for (uint32_t c = 0u; c < 3u; ++c) {
                        const size_t idx = (y * w + x) * 4u + c;
                        const uint32_t d = static_cast<uint32_t>(std::abs(static_cast<int>(a[idx]) - static_cast<int>(b[idx])));
                        maxDiff = std::max(maxDiff, d);
                    }
                }
            }
            return maxDiff;
        };

        struct TerrainV252 {
            float x, y, z;
            float nx, ny, nz;
            DWORD diffuse;
            float u0, v0;
            float u1, v1;
        };
        static_assert(sizeof(TerrainV252) == 44, "0x252 stride");

        struct MeshV112 {
            float x, y, z;
            float nx, ny, nz;
            float u, v;
        };
        static_assert(sizeof(MeshV112) == 32, "0x112 stride");

        struct UiV144 {
            float x, y, z, rhw;
            DWORD diffuse;
            float u, v;
        };
        static_assert(sizeof(UiV144) == 28, "0x144 stride");

        const WORD quadIdx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
        const D3DMATRIX idMat = MakeIdentityD3DMatrix();
        const D3DMATRIX camProj = MakePerspectiveFovLhForTest(1.0471975f, 1.0f, 1.0f, 400.0f);

        // Large SoA Z-up ground plane quad spanning [-60..+60] in XY at z=0 with flat ground normal (0, 0, +1).
        const TerrainV252 zUpTerrainQuad[4] = {
            {-60.0f,  60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f, 0.0f, 0.0f},
            { 60.0f,  60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f, 1.0f, 0.0f},
            { 60.0f, -60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f, 1.0f, 1.0f},
            {-60.0f, -60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f, 0.0f, 1.0f},
        };

        IDirectDrawSurface7* baseGrayTex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* neutralModTex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* rttTex = createSurface(64u, 64u, kDDSCAPS_TEXTURE | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY, PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* rttZ = createSurface(64u, 64u, kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY, PixelFormat::Z16);

        if (baseGrayTex && neutralModTex && rttTex && rttZ) {
            fillSolidArgb(baseGrayTex, 0xFFA0A0A0u);   // 160/255 mid-bright gray (zero clipping headroom both ways)
            fillSolidArgb(neutralModTex, 0xFF808080u); // 128/255 neutral MODULATE2X
            EXPECT(rttTex->AddAttachedSurface(rttZ) == kDD_OK);

            D3DLIGHT7 zUpSun{};
            zUpSun.dltType = kD3DLIGHT_DIRECTIONAL;
            zUpSun.dcvDiffuse = {1.0f, 1.0f, 1.0f, 1.0f};
            zUpSun.dcvAmbient = {0.2f, 0.2f, 0.2f, 1.0f};
            // Angled sun shining down (-Z) and toward (+X, +Y) in SoA Z-up world coordinates.
            zUpSun.dvDirection = {0.60f, 0.30f, -0.7416198f};

            auto setupZUpCamera = [&](float camZ, bool enableSun) {
                const D3DMATRIX camView = MakeLookAtLhForTest(0.0f, 0.0f, camZ, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, const_cast<D3DMATRIX*>(&camView)) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, const_cast<D3DMATRIX*>(&camProj)) == kD3D_OK);
                EXPECT(dev->SetLight(0u, &zUpSun) == kD3D_OK);
                EXPECT(dev->LightEnable(0u, enableSun ? TRUE : FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE) == kD3D_OK);
            };

            auto drawDirectTerrainQuad = [&](const TerrainV252 quad[4]) {
                SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
                EXPECT(dev->SetTexture(0u, baseGrayTex) == kD3D_OK);
                EXPECT(dev->SetTexture(1u, neutralModTex) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAOP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_MODULATE2X) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG2, kD3DTA_CURRENT) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_ALPHAOP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x252u, const_cast<TerrainV252*>(quad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->SetTexture(1u, nullptr) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
            };

            // Disable CSM first to exercise the Immediate path (Bunker / Shadows=0).
            ShadowsConfig shadowCfg{};
            shadowCfg.enabled = false;
            backend->SetShadowsConfigOverride(true, shadowCfg);
            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));

            // --- 1. MicroDetail=0 Baseline (Near Camera) ---
            TerrainConfig tcfg{};
            tcfg.microDetail = false;
            tcfg.microDetailStrength = 0.22f;
            tcfg.microNormalStrength = 0.18f;
            tcfg.microDetailScale = 1.6f;
            tcfg.microDetailFadeStart = 20.0f;
            tcfg.microDetailFadeEnd = 40.0f;
            backend->SetTerrainConfigOverride(true, tcfg);

            setupZUpCamera(12.0f, true);
            EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(dev->BeginScene() == kD3D_OK);
            drawDirectTerrainQuad(zUpTerrainQuad);
            EXPECT(dev->EndScene() == kD3D_OK);

            std::vector<uint8_t> imgOffNear;
            uint32_t rw = 0u, rh = 0u;
            EXPECT(readSurfaceImage(mainRt, imgOffNear, rw, rh) && rw == kW && rh == kH);
            const RegionStats stOffNear = computeChannelStats(imgOffNear, rw, 16u, 16u, 112u, 112u, 0u);
            EXPECT(stOffNear.stddev < 0.05);
            EXPECT(std::fabs(stOffNear.mean - 160.0) <= 2.0);

            // --- 2. Near-Camera MicroDetail=1 (Direct 0x252 Immediate Path): Contrast + Preserved Mean ---
            tcfg.microDetail = true;
            backend->SetTerrainConfigOverride(true, tcfg);

            setupZUpCamera(12.0f, true);
            EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(dev->BeginScene() == kD3D_OK);
            drawDirectTerrainQuad(zUpTerrainQuad);
            EXPECT(dev->EndScene() == kD3D_OK);

            std::vector<uint8_t> imgOnNear;
            EXPECT(readSurfaceImage(mainRt, imgOnNear, rw, rh));
            const RegionStats stOnNear = computeChannelStats(imgOnNear, rw, 16u, 16u, 112u, 112u, 0u);
            EXPECT(stOnNear.stddev >= 4.0 && stOnNear.stddev <= 45.0);
            EXPECT(static_cast<double>(stOnNear.minVal) < stOnNear.mean - 6.0);
            EXPECT(static_cast<double>(stOnNear.maxVal) > stOnNear.mean + 6.0);
            EXPECT(std::fabs(stOnNear.mean - stOffNear.mean) <= 4.0);

            // Verify MicroDetailScale changes the world-space procedural pattern.
            TerrainConfig tcfgScaled = tcfg;
            tcfgScaled.microDetailScale = 3.2f;
            backend->SetTerrainConfigOverride(true, tcfgScaled);
            setupZUpCamera(12.0f, true);
            EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(dev->BeginScene() == kD3D_OK);
            drawDirectTerrainQuad(zUpTerrainQuad);
            EXPECT(dev->EndScene() == kD3D_OK);

            std::vector<uint8_t> imgScaled;
            EXPECT(readSurfaceImage(mainRt, imgScaled, rw, rh));
            EXPECT(maxChannelDiff(imgOnNear, imgScaled, rw, 16u, 16u, 112u, 112u) >= 12u);

            // --- 3. Micro-Normal Directional Sun Modulation (DetailStrength=0, NormalStrength=0.35) ---
            TerrainConfig tcfgNormalOnly = tcfg;
            tcfgNormalOnly.microDetailStrength = 0.0f;
            tcfgNormalOnly.microNormalStrength = 0.35f;
            backend->SetTerrainConfigOverride(true, tcfgNormalOnly);

            setupZUpCamera(12.0f, true);
            EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(dev->BeginScene() == kD3D_OK);
            drawDirectTerrainQuad(zUpTerrainQuad);
            EXPECT(dev->EndScene() == kD3D_OK);

            std::vector<uint8_t> imgNormSun;
            EXPECT(readSurfaceImage(mainRt, imgNormSun, rw, rh));
            const RegionStats stNormSun = computeChannelStats(imgNormSun, rw, 16u, 16u, 112u, 112u, 0u);
            EXPECT(stNormSun.stddev >= 2.5);
            EXPECT(std::fabs(stNormSun.mean - stOffNear.mean) <= 4.0);

            // With light 0 disabled (zero sunDirWorld), micro-normal-only mode cleanly produces zero modulation.
            setupZUpCamera(12.0f, false);
            EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(dev->BeginScene() == kD3D_OK);
            drawDirectTerrainQuad(zUpTerrainQuad);
            EXPECT(dev->EndScene() == kD3D_OK);

            std::vector<uint8_t> imgNormNoSun;
            EXPECT(readSurfaceImage(mainRt, imgNormNoSun, rw, rh));
            const RegionStats stNormNoSun = computeChannelStats(imgNormNoSun, rw, 16u, 16u, 112u, 112u, 0u);
            EXPECT(stNormNoSun.stddev < 0.05);

            // --- 4. Smooth Camera-Distance Fade & Far-Camera Complete Fade-Out (> fadeEnd) ---
            backend->SetTerrainConfigOverride(true, tcfg);

            // Mid-fade at camZ=30 (halfway between fadeStart=20 and fadeEnd=40).
            setupZUpCamera(30.0f, true);
            EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(dev->BeginScene() == kD3D_OK);
            drawDirectTerrainQuad(zUpTerrainQuad);
            EXPECT(dev->EndScene() == kD3D_OK);

            std::vector<uint8_t> imgMidFade;
            EXPECT(readSurfaceImage(mainRt, imgMidFade, rw, rh));
            const RegionStats stMidFade = computeChannelStats(imgMidFade, rw, 48u, 48u, 80u, 80u, 0u);
            EXPECT(stMidFade.stddev > 0.5 && stMidFade.stddev < stOnNear.stddev);

            // Far camera at camZ=55 (> fadeEnd=40): MicroDetail=1 must match MicroDetail=0 exactly!
            setupZUpCamera(55.0f, true);
            EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(dev->BeginScene() == kD3D_OK);
            drawDirectTerrainQuad(zUpTerrainQuad);
            EXPECT(dev->EndScene() == kD3D_OK);
            std::vector<uint8_t> imgOnFar;
            EXPECT(readSurfaceImage(mainRt, imgOnFar, rw, rh));

            TerrainConfig tcfgOff = tcfg;
            tcfgOff.microDetail = false;
            backend->SetTerrainConfigOverride(true, tcfgOff);
            setupZUpCamera(55.0f, true);
            EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(dev->BeginScene() == kD3D_OK);
            drawDirectTerrainQuad(zUpTerrainQuad);
            EXPECT(dev->EndScene() == kD3D_OK);
            std::vector<uint8_t> imgOffFar;
            EXPECT(readSurfaceImage(mainRt, imgOffFar, rw, rh));

            const RegionStats stOnFar = computeChannelStats(imgOnFar, rw, 32u, 32u, 96u, 96u, 0u);
            EXPECT(stOnFar.stddev < 0.05);
            EXPECT(maxChannelDiff(imgOnFar, imgOffFar, rw, 32u, 32u, 96u, 96u) == 0u);

            // --- 5. Mission Recorded CSM Path + ProcessVerticesLink (0x252 -> 0x2C4) + Shadow Attenuation ---
            {
                D3DVERTEXBUFFERDESC srcVbDesc{sizeof(D3DVERTEXBUFFERDESC), 0u, 0x252u, 4u};
                D3DVERTEXBUFFERDESC dstVbDesc{sizeof(D3DVERTEXBUFFERDESC), kD3DVBCAPS_SYSTEMMEMORY, 0x2C4u, 4u};
                IDirect3DVertexBuffer7* terrainSrcVb = nullptr;
                IDirect3DVertexBuffer7* terrainDstVb = nullptr;
                EXPECT(d3d->CreateVertexBuffer(&srcVbDesc, &terrainSrcVb, 0u) == kD3D_OK);
                EXPECT(d3d->CreateVertexBuffer(&dstVbDesc, &terrainDstVb, 0u) == kD3D_OK);

                if (terrainSrcVb && terrainDstVb) {
                    void* pSrc = nullptr;
                    EXPECT(terrainSrcVb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY, &pSrc, nullptr) == kD3D_OK);
                    std::memcpy(pSrc, zUpTerrainQuad, sizeof(zUpTerrainQuad));
                    EXPECT(terrainSrcVb->Unlock() == kD3D_OK);

                    shadowCfg.enabled = true;
                    shadowCfg.resolution = 1024u;
                    shadowCfg.cascade0Distance = 18.0f;
                    shadowCfg.cascade1Distance = 55.0f;
                    shadowCfg.cascade2Distance = 135.0f;
                    shadowCfg.strength = 0.85f;
                    backend->SetShadowsConfigOverride(true, shadowCfg);
                    SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));

                    // Run Mission frame with MicroDetail=1 via ProcessVerticesLink (0x252 -> 0x2C4).
                    backend->SetTerrainConfigOverride(true, tcfg);
                    setupZUpCamera(12.0f, true);
                    EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                    EXPECT(dev->BeginScene() == kD3D_OK);
                    SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
                    EXPECT(terrainDstVb->ProcessVertices(kD3DVOP_TRANSFORM, 0u, 4u, terrainSrcVb, 0u, dev, 0u) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, baseGrayTex) == kD3D_OK);
                    EXPECT(dev->SetTexture(1u, neutralModTex) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_MODULATE2X) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG2, kD3DTA_CURRENT) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitiveVB(
                        kD3DPT_TRIANGLELIST, terrainDstVb, 0u, 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                    EXPECT(dev->SetTexture(1u, nullptr) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                    SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
                    EXPECT(dev->EndScene() == kD3D_OK);

                    EXPECT(IsBridgeCsmReady());
                    std::vector<uint8_t> imgMissionOn;
                    EXPECT(readSurfaceImage(mainRt, imgMissionOn, rw, rh));
                    const RegionStats stMissionOn = computeChannelStats(imgMissionOn, rw, 16u, 16u, 112u, 112u, 0u);
                    EXPECT(stMissionOn.stddev >= 4.0 && stMissionOn.stddev <= 45.0);
                    EXPECT(std::fabs(stMissionOn.mean - stOffNear.mean) <= 4.0);

                    // Verify CSM shadow attenuates micro-normal direct-sun highlights on shadowed terrain:
                    // Place an opaque caster behind the camera toward the sun (z=18, captured by CSM pullback)
                    // centered at (-14.6, -7.3, 18) so its shadow covers the visible terrain center without
                    // occluding the camera view at (0, 0, 12).
                    const MeshV112 shadowRoof[4] = {
                        {-24.6f,   2.7f, 18.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
                        { -4.6f,   2.7f, 18.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f},
                        { -4.6f, -17.3f, 18.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f},
                        {-24.6f, -17.3f, 18.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f},
                    };
                    backend->SetTerrainConfigOverride(true, tcfgNormalOnly);
                    setupZUpCamera(12.0f, true);
                    EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                    EXPECT(dev->BeginScene() == kD3D_OK);
                    SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
                    EXPECT(terrainDstVb->ProcessVertices(kD3DVOP_TRANSFORM, 0u, 4u, terrainSrcVb, 0u, dev, 0u) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, baseGrayTex) == kD3D_OK);
                    EXPECT(dev->SetTexture(1u, neutralModTex) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_MODULATE2X) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG2, kD3DTA_CURRENT) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitiveVB(
                        kD3DPT_TRIANGLELIST, terrainDstVb, 0u, 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                    EXPECT(dev->SetTexture(1u, nullptr) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                    SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshV112*>(shadowRoof), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    EXPECT(dev->EndScene() == kD3D_OK);

                    std::vector<uint8_t> imgShadowedNorm;
                    EXPECT(readSurfaceImage(mainRt, imgShadowedNorm, rw, rh));
                    const RegionStats stShadowedNorm = computeChannelStats(imgShadowedNorm, rw, 40u, 40u, 88u, 88u, 0u);
                    // Shadowed center is darkened (~0.422 * 160 = ~68) and has zero direct-sun micro-normal ripple!
                    EXPECT(stShadowedNorm.mean >= 45.0 && stShadowedNorm.mean <= 85.0);
                    EXPECT(stShadowedNorm.stddev < 0.5);
                }

                if (terrainDstVb) terrainDstVb->Release();
                if (terrainSrcVb) terrainSrcVb->Release();
            }

            // Restore immediate Bunker mode for isolation checks.
            shadowCfg.enabled = false;
            backend->SetShadowsConfigOverride(true, shadowCfg);
            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));
            backend->SetTerrainConfigOverride(true, tcfg);

            // --- 6. Zero Effect on 2D XYZRHW UI Quad (0x144), Non-Terrain 3D Mesh (0x112), Vertical Cliff & RTT ---
            {
                const UiV144 uiQuad[4] = {
                    {-0.5f,       -0.5f,       0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
                    {kW - 0.5f,   -0.5f,       0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
                    {kW - 0.5f,   kH - 0.5f,   0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
                    {-0.5f,       kH - 0.5f,   0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
                };

                // Even if PassTag::LandscapeTerrain is active, 2D XYZRHW UI MUST NEVER receive micro-detail!
                setupZUpCamera(12.0f, true);
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
                EXPECT(dev->SetTexture(0u, baseGrayTex) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x144u, const_cast<UiV144*>(uiQuad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
                EXPECT(dev->EndScene() == kD3D_OK);

                std::vector<uint8_t> imgUi;
                EXPECT(readSurfaceImage(mainRt, imgUi, rw, rh));
                const RegionStats stUi = computeChannelStats(imgUi, rw, 8u, 8u, 120u, 120u, 0u);
                EXPECT(stUi.stddev < 0.05);
                EXPECT(stUi.minVal == 160u && stUi.maxVal == 160u);

                // Non-terrain 3D mesh (0x112 outside LandscapeTerrain) must also be completely unaffected.
                const MeshV112 meshQuad[4] = {
                    {-60.0f,  60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
                    { 60.0f,  60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f},
                    { 60.0f, -60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f},
                    {-60.0f, -60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f},
                };
                setupZUpCamera(12.0f, true);
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->SetTexture(0u, baseGrayTex) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshV112*>(meshQuad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                std::vector<uint8_t> imgMesh;
                EXPECT(readSurfaceImage(mainRt, imgMesh, rw, rh));
                const RegionStats stMesh = computeChannelStats(imgMesh, rw, 16u, 16u, 112u, 112u, 0u);
                EXPECT(stMesh.stddev < 0.05);
                EXPECT(stMesh.minVal == 160u && stMesh.maxVal == 160u);

                // Vertical cliff normal (1, 0, 0) has abs(N.z) == 0 -> slopeWeight == 0 (no planar stretch).
                TerrainV252 cliffQuad[4];
                std::memcpy(cliffQuad, zUpTerrainQuad, sizeof(cliffQuad));
                for (auto& v : cliffQuad) {
                    v.nx = 1.0f;
                    v.ny = 0.0f;
                    v.nz = 0.0f;
                }
                setupZUpCamera(12.0f, true);
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                drawDirectTerrainQuad(cliffQuad);
                EXPECT(dev->EndScene() == kD3D_OK);

                std::vector<uint8_t> imgCliff;
                EXPECT(readSurfaceImage(mainRt, imgCliff, rw, rh));
                const RegionStats stCliff = computeChannelStats(imgCliff, rw, 16u, 16u, 112u, 112u, 0u);
                EXPECT(stCliff.stddev < 0.05);

                // Offscreen RTT target must NEVER receive terrain micro-detail even during PassTag::LandscapeTerrain.
                EXPECT(dev->SetRenderTarget(rttTex, 0u) == kD3D_OK);
                setupZUpCamera(12.0f, true);
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                drawDirectTerrainQuad(zUpTerrainQuad);
                EXPECT(dev->EndScene() == kD3D_OK);
                EXPECT(dev->SetRenderTarget(mainRt, 0u) == kD3D_OK);

                std::vector<uint8_t> imgRtt;
                uint32_t rttW = 0u, rttH = 0u;
                EXPECT(readSurfaceImage(rttTex, imgRtt, rttW, rttH) && rttW == 64u && rttH == 64u);
                const RegionStats stRtt = computeChannelStats(imgRtt, rttW, 8u, 8u, 56u, 56u, 0u);
                EXPECT(stRtt.stddev < 0.05);
            }

            // --- 7. Slice 2 Follow-up f4: Stage 0 ALPHAOP == D3DTOP_DISABLE Blocks Stage 1 ALPHAOP ---
            {
                IDirectDrawSurface7* s0Tex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
                IDirectDrawSurface7* s1Tex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
                if (s0Tex && s1Tex) {
                    fillSolidArgb(s0Tex, 0x40808080u); // RGB=128, A=64
                    fillSolidArgb(s1Tex, 0x20808080u); // RGB=128, A=32

                    const UiV144 quadF4[4] = {
                        {-0.5f,     -0.5f,     0.5f, 1.0f, 0xC8FFFFFFu, 0.0f, 0.0f}, // Diffuse A=200
                        {kW - 0.5f, -0.5f,     0.5f, 1.0f, 0xC8FFFFFFu, 1.0f, 0.0f},
                        {kW - 0.5f, kH - 0.5f, 0.5f, 1.0f, 0xC8FFFFFFu, 1.0f, 1.0f},
                        {-0.5f,     kH - 0.5f, 0.5f, 1.0f, 0xC8FFFFFFu, 0.0f, 1.0f},
                    };

                    // Case A: Stage 0 ALPHAOP == D3DTOP_DISABLE -> Stage 1 ALPHAOP must be blocked (alpha stays diffuse 200),
                    // while Stage 1 COLOROP still modulates RGB (128 * 128 / 255 ~= 64).
                    EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                    EXPECT(dev->BeginScene() == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, s0Tex) == kD3D_OK);
                    EXPECT(dev->SetTexture(1u, s1Tex) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAOP, kD3DTOP_DISABLE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_MODULATE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG2, kD3DTA_CURRENT) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_ALPHAOP, kD3DTOP_SELECTARG1) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_ALPHAARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_TEXCOORDINDEX, 0u) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST, 0x144u, const_cast<UiV144*>(quadF4), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    EXPECT(dev->EndScene() == kD3D_OK);

                    std::vector<uint8_t> imgF4Blocked;
                    EXPECT(readSurfaceImage(mainRt, imgF4Blocked, rw, rh));
                    EXPECT(PixelNear(&imgF4Blocked[(64u * rw + 64u) * 4u], 64u, 64u, 64u, 200u, 3u));

                    // Case B: Stage 0 ALPHAOP == SELECTARG1 (DIFFUSE) -> Stage 1 ALPHAOP runs and outputs alpha = 32!
                    EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                    EXPECT(dev->BeginScene() == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAOP, kD3DTOP_SELECTARG1) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAARG1, kD3DTA_DIFFUSE) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST, 0x144u, const_cast<UiV144*>(quadF4), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                    EXPECT(dev->SetTexture(1u, nullptr) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_ALPHAOP, kD3DTOP_DISABLE) == kD3D_OK);
                    EXPECT(dev->EndScene() == kD3D_OK);

                    std::vector<uint8_t> imgF4Active;
                    EXPECT(readSurfaceImage(mainRt, imgF4Active, rw, rh));
                    EXPECT(PixelNear(&imgF4Active[(64u * rw + 64u) * 4u], 64u, 64u, 64u, 32u, 3u));
                }

                if (s1Tex) s1Tex->Release();
                if (s0Tex) s0Tex->Release();
            }
        }

        if (rttZ) rttZ->Release();
        if (rttTex) rttTex->Release();
        if (neutralModTex) neutralModTex->Release();
        if (baseGrayTex) baseGrayTex->Release();
    }

    if (dev) EXPECT(dev->Release() == 0u);
    if (mainZ) mainZ->Release();
    if (mainRt) mainRt->Release();
    if (d3d) d3d->Release();
    dd7->Release();

    ResetBridgeState();

    EXPECT(Dx7Direct3DDevice::GetLiveDeviceCount() == baselineDevs);
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurfs);
    EXPECT(Dx7VertexBuffer::GetLiveVertexBufferCount() == baselineVbs);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

// ---------------------------------------------------------------------------
// S2-10 Audit Regressions: Retail soa.exe 0x623828 / 0x623A70 Bit Checks,
// Render-Thread Ownership + EnsureCpuCoherentFromGpu Error Handling, and
// StateBlockRecord RAII Destructor / Move-Assignment
// ---------------------------------------------------------------------------

void TestRetailSoaAbiBitChecksRenderThreadAndStateBlockRaii() {
    using namespace bw::dx7;

    const int64_t baselineSurfs = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    // --- Part A: P0-01 & P0-02 Retail soa.exe literal numeric bit checks (0x623828 & 0x623A70) ---
    {
        IDirectDraw7* dd7 = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
        EXPECT(dd7 != nullptr);
        if (dd7) {
            DDCAPS hal{};
            hal.dwSize = sizeof(hal);
            DDCAPS hel{};
            hel.dwSize = sizeof(hel);
            EXPECT(dd7->GetCaps(&hal, &hel) == kDD_OK);

            // Literal SDK bitmask values for DDBD_16 | DDBD_24 | DDBD_32 (0x0400 | 0x0200 | 0x0100 = 0x0700).
            EXPECT(hal.dwZBufferBitDepths == 0x0700u);
            EXPECT(hel.dwZBufferBitDepths == 0x0700u);

            IDirect3D7* d3d = nullptr;
            EXPECT(dd7->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);
            EXPECT(d3d != nullptr);
            if (d3d) {
                struct EnumCap {
                    bool found = false;
                    D3DDEVICEDESC7 desc{};
                } cap{};

                auto enumDevCb = [](LPSTR, LPSTR, D3DDEVICEDESC7* d, LPVOID ctx) -> HRESULT {
                    auto* c = static_cast<EnumCap*>(ctx);
                    if (d && !c->found) {
                        c->desc = *d;
                        c->found = true;
                    }
                    return kD3DENUMRET_OK;
                };
                EXPECT(d3d->EnumDevices(enumDevCb, &cap) == kD3D_OK);
                EXPECT(cap.found);

                // Reproduce soa.exe 0x623826..0x62383B verbatim:
                //   mov edx, eax
                //   shr eax, 0x10; and al, 1 -> [esi+0x20D] (HW T&L, bit 16 = 0x00010000)
                //   shr edx, 0x13; and dl, 1 -> [esi+0x20C] (HW rasterization, bit 19 = 0x00080000)
                const DWORD devCaps = cap.desc.dwDevCaps;
                const uint8_t retailHwTnL = static_cast<uint8_t>((devCaps >> 0x10u) & 1u);
                const uint8_t retailHwRast = static_cast<uint8_t>((devCaps >> 0x13u) & 1u);
                EXPECT(retailHwTnL == 1u);
                EXPECT(retailHwRast == 1u);

                // Literal bit depth masks: render = DDBD_16 | DDBD_32 (0x0500),
                // Z-buffer = DDBD_16 | DDBD_24 | DDBD_32 (0x0700).
                EXPECT(cap.desc.dwDeviceRenderBitDepth == 0x0500u);
                EXPECT(cap.desc.dwDeviceZBufferBitDepth == 0x0700u);

                // Reproduce soa.exe 0x623A70..0x623AC8 verbatim against EnumZBufferFormats:
                //   cmp dword ptr [pf+4], 0x400 (DDPF_ZBUFFER)
                //   ch = (dwDeviceZBufferBitDepth >> 8) & 0xFF
                //   test ch, 8 -> 8-bit; test ch, 4 -> 16-bit; test ch, 2 -> 24-bit; test ch, 1 -> 32-bit
                struct ZCheckCtx {
                    DWORD devZMask = 0u;
                    bool matched16 = false;
                    bool matched24 = false;
                    bool matched32 = false;
                    bool matched8 = false;
                } zctx{};
                zctx.devZMask = cap.desc.dwDeviceZBufferBitDepth;

                auto enumZCb = [](DDPIXELFORMAT* pf, LPVOID ctx) -> HRESULT {
                    auto* z = static_cast<ZCheckCtx*>(ctx);
                    if (!pf || pf->dwFlags != 0x00000400u) {
                        return kD3DENUMRET_OK;
                    }
                    const uint8_t ch = static_cast<uint8_t>((z->devZMask >> 8u) & 0xFFu);
                    if ((ch & 8u) != 0u && pf->dwZBufferBitDepth == 8u) z->matched8 = true;
                    if ((ch & 4u) != 0u && pf->dwZBufferBitDepth == 16u) z->matched16 = true;
                    if ((ch & 2u) != 0u && pf->dwZBufferBitDepth == 24u) z->matched24 = true;
                    if ((ch & 1u) != 0u && pf->dwZBufferBitDepth == 32u) z->matched32 = true;
                    return kD3DENUMRET_OK;
                };
                EXPECT(d3d->EnumZBufferFormats(cap.desc.deviceGUID, enumZCb, &zctx) == kD3D_OK);
                EXPECT(!zctx.matched8);
                EXPECT(zctx.matched16);
                EXPECT(zctx.matched24);
                EXPECT(zctx.matched32);

                d3d->Release();
            }
            dd7->Release();
        }
    }

    // --- Part B: S2-12 Multithreaded GPU Readback, ID3D10Multithread & Device-Lost Propagation ---
    {
        IDirectDraw7* dd7 = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
        EXPECT(dd7 != nullptr);
        if (dd7) {
            auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
            D3D11BackendOptions opts{};
            opts.forceWarp = true;
            opts.overrideVSync = true;
            opts.vsyncValue = false;
            ddImpl->ConfigureD3D11Backend(opts);

            D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
            EXPECT(backend != nullptr);
            if (backend) {
                EXPECT(backend->GetRenderThreadId() == GetCurrentThreadId());
                EXPECT(backend->IsOnRenderThread());
                EXPECT(backend->IsMultithreadProtected());

                auto makeSurf32 = [&](DWORD w, DWORD h, DWORD caps) -> IDirectDrawSurface7* {
                    DDSURFACEDESC2 d{};
                    d.dwSize = sizeof(d);
                    d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                    d.ddsCaps.dwCaps = caps;
                    d.dwWidth = w;
                    d.dwHeight = h;
                    d.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
                    IDirectDrawSurface7* s = nullptr;
                    EXPECT(dd7->CreateSurface(&d, &s, nullptr) == kDD_OK);
                    return s;
                };

                auto fillSolid = [](IDirectDrawSurface7* s, uint32_t argb) {
                    DDSURFACEDESC2 ld{};
                    ld.dwSize = sizeof(ld);
                    if (s->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) != kDD_OK) return false;
                    for (DWORD y = 0; y < ld.dwHeight; ++y) {
                        auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
                        for (DWORD x = 0; x < ld.dwWidth; ++x) row[x] = argb;
                    }
                    return s->Unlock(nullptr) == kDD_OK;
                };

                IDirectDrawSurface7* greenSrc = makeSurf32(32, 32, kDDSCAPS_OFFSCREENPLAIN);
                IDirectDrawSurface7* gpuRtt = makeSurf32(32, 32, kDDSCAPS_TEXTURE | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY);
                IDirectDrawSurface7* cpuDst = makeSurf32(32, 32, kDDSCAPS_OFFSCREENPLAIN);
                IDirectDrawSurface7* keyCpuSrc = makeSurf32(32, 32, kDDSCAPS_OFFSCREENPLAIN);

                if (greenSrc && gpuRtt && cpuDst && keyCpuSrc) {
                    Dx7Surface* gpuImpl = Dx7Surface::FromInterface(gpuRtt);
                    EXPECT(fillSolid(gpuRtt, 0xFFFF0000u));     // CPU backing is stale RED
                    EXPECT(fillSolid(greenSrc, 0xFF00FF00u));   // GPU render paints GREEN
                    EXPECT(fillSolid(cpuDst, 0xFF112233u));
                    EXPECT(fillSolid(keyCpuSrc, 0xFF0000FFu));
                    DDCOLORKEY srcCk{0xFFFF00FFu, 0xFFFF00FFu};
                    EXPECT(keyCpuSrc->SetColorKey(kDDCKEY_SRCBLT, &srcCk) == kDD_OK);

                    const uint64_t rbBefore = backend->GetStats().gpuReadbacks;
                    const uint64_t bgRbBefore = backend->GetStats().backgroundThreadReadbacks;

                    // Render GREEN onto gpuRtt on the render thread -> marks gpuRtt GPU-authoritative.
                    EXPECT(backend->RenderSurfaceToSurface(
                        Dx7Surface::FromInterface(greenSrc), gpuImpl, nullptr, nullptr));
                    EXPECT(gpuImpl->IsGpuAuthoritative());

                    // Background LoadThread probe:
                    // Serialized under contextMutex_, every GPU-authoritative readback path
                    // (direct ReadbackTexture2D, Lock(0x811), GetDC, Blt src, Blt sub-rect colorfill,
                    // Blt sub-rect dst, Blt colorkey-discovered dst) must succeed cleanly from a
                    // non-render thread and observe the exact GPU-rendered GREEN pixel.
                    auto runOnBgThread = [](auto&& fn) {
                        bool ok = false;
                        std::thread th([&]() { ok = fn(); });
                        th.join();
                        return ok;
                    };

                    // 1. Direct ReadbackTexture2D + Lock(0x811 = WAIT | READONLY | NOSYSLOCK) on background thread.
                    EXPECT(runOnBgThread([&]() {
                        if (backend->IsOnRenderThread()) return false;

                        std::vector<uint8_t> tmpRb;
                        uint32_t tw = 0u, th = 0u;
                        if (!backend->ReadbackTexture2D(gpuImpl->GetGpuTexture(), 0u, tmpRb, tw, th)) return false;
                        if (tw != 32u || th != 32u || !PixelNear(tmpRb.data(), 0u, 255u, 0u, 255u)) return false;

                        DDSURFACEDESC2 ld{};
                        ld.dwSize = sizeof(ld);
                        if (gpuRtt->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_READONLY | kDDLOCK_NOSYSLOCK, nullptr) != kDD_OK) {
                            return false;
                        }
                        const uint32_t px = *reinterpret_cast<const uint32_t*>(ld.lpSurface);
                        if (gpuRtt->Unlock(nullptr) != kDD_OK) return false;
                        return px == 0xFF00FF00u && !gpuImpl->IsGpuAuthoritative();
                    }));

                    // 2. GetDC on GPU-authoritative surface from background thread reads back GREEN cleanly.
                    EXPECT(fillSolid(gpuRtt, 0xFFFF0000u));
                    EXPECT(backend->RenderSurfaceToSurface(
                        Dx7Surface::FromInterface(greenSrc), gpuImpl, nullptr, nullptr));
                    EXPECT(gpuImpl->IsGpuAuthoritative());
                    EXPECT(runOnBgThread([&]() {
                        HDC hdc = nullptr;
                        if (gpuRtt->GetDC(&hdc) != kDD_OK || !hdc) return false;
                        const COLORREF c = GetPixel(hdc, 4, 4);
                        const bool ok = (GetRValue(c) == 0u && GetGValue(c) == 255u && GetBValue(c) == 0u);
                        if (gpuRtt->ReleaseDC(hdc) != kDD_OK) return false;
                        return ok && !gpuImpl->IsGpuAuthoritative();
                    }));

                    // 3. Blt reading FROM GPU-authoritative surface on background thread copies GREEN.
                    EXPECT(fillSolid(gpuRtt, 0xFFFF0000u));
                    EXPECT(backend->RenderSurfaceToSurface(
                        Dx7Surface::FromInterface(greenSrc), gpuImpl, nullptr, nullptr));
                    EXPECT(runOnBgThread([&]() {
                        if (cpuDst->Blt(nullptr, gpuRtt, nullptr, kDDBLT_WAIT, nullptr) != kDD_OK) return false;
                        DDSURFACEDESC2 ld{};
                        ld.dwSize = sizeof(ld);
                        if (cpuDst->Lock(nullptr, &ld, kDDLOCK_READONLY | kDDLOCK_WAIT, nullptr) != kDD_OK) return false;
                        const uint32_t px = *reinterpret_cast<const uint32_t*>(ld.lpSurface);
                        if (cpuDst->Unlock(nullptr) != kDD_OK) return false;
                        return px == 0xFF00FF00u;
                    }));

                    // 4. Blt sub-rect colorfill ONTO GPU-authoritative surface on background thread preserves GREEN outside.
                    EXPECT(fillSolid(gpuRtt, 0xFFFF0000u));
                    EXPECT(backend->RenderSurfaceToSurface(
                        Dx7Surface::FromInterface(greenSrc), gpuImpl, nullptr, nullptr));
                    EXPECT(runOnBgThread([&]() {
                        RECT subRc{0, 0, 16, 16};
                        DDBLTFX fillFx{};
                        fillFx.dwSize = sizeof(fillFx);
                        fillFx.dwFillColor = 0xFFFFFFFFu;
                        if (gpuRtt->Blt(&subRc, nullptr, nullptr, kDDBLT_COLORFILL | kDDBLT_WAIT, &fillFx) != kDD_OK) {
                            return false;
                        }
                        DDSURFACEDESC2 ld{};
                        ld.dwSize = sizeof(ld);
                        if (gpuRtt->Lock(nullptr, &ld, kDDLOCK_READONLY | kDDLOCK_WAIT, nullptr) != kDD_OK) return false;
                        const auto* base = static_cast<const uint8_t*>(ld.lpSurface);
                        const uint32_t pxIn = *reinterpret_cast<const uint32_t*>(base);
                        const uint32_t pxOut = *reinterpret_cast<const uint32_t*>(base + 24 * ld.lPitch + 24 * 4);
                        if (gpuRtt->Unlock(nullptr) != kDD_OK) return false;
                        return pxIn == 0xFFFFFFFFu && pxOut == 0xFF00FF00u;
                    }));

                    // 5. Blt with colorkey ONTO GPU-authoritative surface on background thread succeeds cleanly.
                    EXPECT(fillSolid(gpuRtt, 0xFFFF0000u));
                    EXPECT(backend->RenderSurfaceToSurface(
                        Dx7Surface::FromInterface(greenSrc), gpuImpl, nullptr, nullptr));
                    EXPECT(runOnBgThread([&]() {
                        return gpuRtt->Blt(nullptr, keyCpuSrc, nullptr, kDDBLT_WAIT | kDDBLT_KEYSRC, nullptr) == kDD_OK;
                    }));

                    EXPECT(backend->GetStats().gpuReadbacks == rbBefore + 5u);
                    EXPECT(backend->GetStats().backgroundThreadReadbacks == bgRbBefore + 5u);

                    // Device-lost readback propagation -> kDDERR_SURFACELOST.
                    EXPECT(backend->RenderSurfaceToSurface(
                        Dx7Surface::FromInterface(greenSrc), gpuImpl, nullptr, nullptr));
                    EXPECT(gpuImpl->IsGpuAuthoritative());
                    backend->SimulateDeviceLostForTest();
                    DDSURFACEDESC2 ld{};
                    ld.dwSize = sizeof(ld);
                    EXPECT(gpuRtt->Lock(nullptr, &ld, kDDLOCK_READONLY | kDDLOCK_WAIT, nullptr) == kDDERR_SURFACELOST);
                    EXPECT(gpuRtt->IsLost() == kDDERR_SURFACELOST);
                }

                if (keyCpuSrc) keyCpuSrc->Release();
                if (cpuDst) cpuDst->Release();
                if (gpuRtt) gpuRtt->Release();
                if (greenSrc) greenSrc->Release();

                // Verify Shutdown resets renderThreadId_ and re-Initialize recaptures it.
                ddImpl->ReleaseAllSurfaceGpuResources();
                backend->Shutdown();
                EXPECT(backend->GetRenderThreadId() == 0u);
                EXPECT(!backend->IsOnRenderThread());
                EXPECT(backend->Initialize(opts));
                EXPECT(backend->GetRenderThreadId() == GetCurrentThreadId());
                EXPECT(backend->IsOnRenderThread());
                EXPECT(backend->IsMultithreadProtected());
            }

            dd7->Release();
        }
    }

    // --- Part C: P2-01 (f1) StateBlockRecord RAII destructor & move-assignment ---
    {
        IDirectDraw7* dd7 = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
        EXPECT(dd7 != nullptr);
        if (dd7) {
            auto makeTex = [&](IDirectDrawSurface7** outSurf) {
                DDSURFACEDESC2 d{};
                d.dwSize = sizeof(d);
                d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                d.ddsCaps.dwCaps = kDDSCAPS_TEXTURE;
                d.dwWidth = 8u;
                d.dwHeight = 8u;
                d.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
                return dd7->CreateSurface(&d, outSurf, nullptr);
            };

            IDirectDrawSurface7* texA = nullptr;
            IDirectDrawSurface7* texB = nullptr;
            EXPECT(makeTex(&texA) == kDD_OK && texA != nullptr);
            EXPECT(makeTex(&texB) == kDD_OK && texB != nullptr);

            auto peekRefCount = [](IUnknown* u) -> ULONG {
                u->AddRef();
                return u->Release();
            };

            if (texA && texB) {
                EXPECT(peekRefCount(texA) == 1u);
                EXPECT(peekRefCount(texB) == 1u);

                // 1. Destructor releases owned COM texture refs automatically without Clear().
                {
                    StateBlockRecord scoped;
                    texA->AddRef();
                    scoped.textures.push_back({0u, texA});
                    EXPECT(peekRefCount(texA) == 2u);
                }
                EXPECT(peekRefCount(texA) == 1u);

                // 2. Move constructor transfers ownership cleanly and leaves moved-from empty.
                {
                    StateBlockRecord src;
                    texA->AddRef();
                    src.textures.push_back({0u, texA});
                    src.hasMaterial = true;
                    src.hasViewport = true;
                    EXPECT(peekRefCount(texA) == 2u);

                    StateBlockRecord moved(std::move(src));
                    EXPECT(src.textures.empty());
                    EXPECT(!src.hasMaterial && !src.hasViewport);
                    EXPECT(moved.textures.size() == 1u && moved.textures[0].texture == texA);
                    EXPECT(peekRefCount(texA) == 2u);
                }
                EXPECT(peekRefCount(texA) == 1u);

                // 3. Move-assignment onto a live StateBlockRecord releases previous textures first!
                {
                    StateBlockRecord dst;
                    texA->AddRef();
                    dst.textures.push_back({0u, texA});

                    StateBlockRecord src;
                    texB->AddRef();
                    src.textures.push_back({0u, texB});

                    EXPECT(peekRefCount(texA) == 2u);
                    EXPECT(peekRefCount(texB) == 2u);

                    dst = std::move(src);
                    EXPECT(peekRefCount(texA) == 1u); // Previous texA ref released!
                    EXPECT(peekRefCount(texB) == 2u); // Ownership of texB transferred!
                    EXPECT(src.textures.empty());
                    EXPECT(dst.textures.size() == 1u && dst.textures[0].texture == texB);

                    // Self move-assignment must not release or corrupt owned textures.
                    StateBlockRecord* dstPtr = &dst;
                    dst = std::move(*dstPtr);
                    EXPECT(peekRefCount(texB) == 2u);
                    EXPECT(dst.textures.size() == 1u && dst.textures[0].texture == texB);
                }
                EXPECT(peekRefCount(texA) == 1u);
                EXPECT(peekRefCount(texB) == 1u);
            }

            if (texB) EXPECT(texB->Release() == 0u);
            if (texA) EXPECT(texA->Release() == 0u);
            dd7->Release();
        }
    }

    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurfs);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

// ---------------------------------------------------------------------------
// S2-11 Audit Regressions: Ambient-Preserving CSM (P1-03), ProcessVertices
// Lighting Snapshot (P1-04), Accurate Terrain & Alpha-Test+Blend Casters
// (P1-06), and Per-Octave Nyquist Micro-Detail Attenuation (P1-07)
// ---------------------------------------------------------------------------

void TestS211AuditLightingCsmCastersAndNyquistDetail() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    const int64_t baselineDevs = Dx7Direct3DDevice::GetLiveDeviceCount();
    const int64_t baselineSurfs = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineVbs = Dx7VertexBuffer::GetLiveVertexBufferCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    ResetBridgeState();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
    D3D11BackendOptions warpOpts{};
    warpOpts.forceWarp = true;
    warpOpts.debugLayer = false;
    warpOpts.overrideVSync = true;
    warpOpts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(warpOpts);

    IDirect3D7* d3d = nullptr;
    EXPECT(dd7->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

    auto createSurface = [&](uint32_t w, uint32_t h, DWORD caps, PixelFormat fmt) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 sd{};
        sd.dwSize = sizeof(sd);
        sd.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        sd.ddsCaps.dwCaps = caps;
        sd.dwWidth = w;
        sd.dwHeight = h;
        sd.ddpfPixelFormat = MakePixelFormat(fmt);
        IDirectDrawSurface7* surf = nullptr;
        EXPECT(dd7->CreateSurface(&sd, &surf, nullptr) == kDD_OK);
        return surf;
    };

    auto fillSolidArgb = [](IDirectDrawSurface7* surf, uint32_t argb) {
        DDSURFACEDESC2 ld{};
        ld.dwSize = sizeof(ld);
        EXPECT(surf->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
        for (DWORD y = 0u; y < ld.dwHeight; ++y) {
            auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
            for (DWORD x = 0u; x < ld.dwWidth; ++x) {
                row[x] = argb;
            }
        }
        EXPECT(surf->Unlock(nullptr) == kDD_OK);
    };

    constexpr uint32_t kW = 128u;
    constexpr uint32_t kH = 128u;

    IDirectDrawSurface7* mainRt = createSurface(kW, kH, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainZ = createSurface(kW, kH, kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY, PixelFormat::Z24);
    if (mainRt && mainZ) {
        EXPECT(mainRt->AddAttachedSurface(mainZ) == kDD_OK);
    }

    IDirect3DDevice7* dev = nullptr;
    if (d3d && mainRt) {
        EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRt, &dev) == kD3D_OK);
    }

    D3D11Backend* backend = ddImpl->GetD3D11Backend();
    EXPECT(backend != nullptr && backend->AreShadowShadersReady() && backend->AreFfpShadersReady());

    if (dev && backend && mainRt) {
        struct RegionStats {
            double mean = 0.0;
            double stddev = 0.0;
            uint8_t minVal = 255u;
            uint8_t maxVal = 0u;
        };

        auto readSurfaceImage = [&](IDirectDrawSurface7* surf, std::vector<uint8_t>& outRgba, uint32_t& outW, uint32_t& outH) -> bool {
            Dx7Surface* impl = Dx7Surface::FromInterface(surf);
            if (!impl || !impl->GetGpuTexture()) return false;
            return backend->ReadbackTexture2D(impl->GetGpuTexture(), 0u, outRgba, outW, outH);
        };

        auto readSurfacePx = [&](IDirectDrawSurface7* surf, uint32_t px, uint32_t py, uint8_t outRgba[4]) -> bool {
            std::vector<uint8_t> rb;
            uint32_t rw = 0u, rh = 0u;
            if (!readSurfaceImage(surf, rb, rw, rh) || px >= rw || py >= rh) return false;
            std::memcpy(outRgba, &rb[(py * rw + px) * 4u], 4u);
            return true;
        };

        auto computeChannelStats = [](const std::vector<uint8_t>& rgba, uint32_t w, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t ch) -> RegionStats {
            RegionStats st{};
            double sum = 0.0;
            double sumSq = 0.0;
            uint64_t count = 0u;
            for (uint32_t y = y0; y < y1; ++y) {
                for (uint32_t x = x0; x < x1; ++x) {
                    const uint8_t v = rgba[(y * w + x) * 4u + ch];
                    st.minVal = std::min(st.minVal, v);
                    st.maxVal = std::max(st.maxVal, v);
                    sum += static_cast<double>(v);
                    sumSq += static_cast<double>(v) * static_cast<double>(v);
                    ++count;
                }
            }
            if (count > 0u) {
                st.mean = sum / static_cast<double>(count);
                const double var = std::max(0.0, (sumSq / static_cast<double>(count)) - st.mean * st.mean);
                st.stddev = std::sqrt(var);
            }
            return st;
        };

        struct TerrainV252 {
            float x, y, z;
            float nx, ny, nz;
            DWORD diffuse;
            float u0, v0;
            float u1, v1;
        };
        static_assert(sizeof(TerrainV252) == 44, "0x252 stride");

        struct MeshV112 {
            float x, y, z;
            float nx, ny, nz;
            float u, v;
        };
        static_assert(sizeof(MeshV112) == 32, "0x112 stride");

        const WORD quadIdx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
        const D3DMATRIX idMat = MakeIdentityD3DMatrix();
        const D3DMATRIX camView = MakeLookAtLhForTest(0.0f, 20.0f, -16.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
        const D3DMATRIX camProj = MakePerspectiveFovLhForTest(1.0471975f, 1.0f, 1.0f, 300.0f);
        const D3DMATRIX camVP = MultiplyD3DMatrix(camView, camProj);

        auto worldToMainPixel = [&](float wx, float wy, float wz, uint32_t& outX, uint32_t& outY) {
            const float cx = wx * camVP.m[0][0] + wy * camVP.m[1][0] + wz * camVP.m[2][0] + camVP.m[3][0];
            const float cy = wx * camVP.m[0][1] + wy * camVP.m[1][1] + wz * camVP.m[2][1] + camVP.m[3][1];
            const float cw = wx * camVP.m[0][3] + wy * camVP.m[1][3] + wz * camVP.m[2][3] + camVP.m[3][3];
            const float ndcX = cx / cw;
            const float ndcY = cy / cw;
            outX = static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * static_cast<float>(kW), 0.0f, static_cast<float>(kW - 1u)));
            outY = static_cast<uint32_t>(std::clamp((0.5f - ndcY * 0.5f) * static_cast<float>(kH), 0.0f, static_cast<float>(kH - 1u)));
        };

        // -------------------------------------------------------------------
        // 1. P1-03: Ambient + Emissive Preserving CSM Shadows on Lit 3D Object
        // -------------------------------------------------------------------
        {
            ShadowsConfig shadowCfg{};
            shadowCfg.enabled = true;
            shadowCfg.resolution = 1024u;
            shadowCfg.cascade0Distance = 18.0f;
            shadowCfg.cascade1Distance = 55.0f;
            shadowCfg.cascade2Distance = 135.0f;
            shadowCfg.softness = 0.65f;
            shadowCfg.strength = 1.0f; // Full direct-sun shadow to prove ambient+emissive never crush to 0!
            backend->SetShadowsConfigOverride(true, shadowCfg);

            TerrainConfig noDetail{};
            noDetail.microDetail = false;
            backend->SetTerrainConfigOverride(true, noDetail);

            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
            SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));

            D3DLIGHT7 sun{};
            sun.dltType = kD3DLIGHT_DIRECTIONAL;
            sun.dcvDiffuse = {0.85f, 0.85f, 0.85f, 1.0f};
            sun.dcvAmbient = {0.10f, 0.10f, 0.10f, 1.0f};
            sun.dvDirection = {0.70710678f, -0.70710678f, 0.0f}; // NdotL on +Y normal = 0.7071 -> direct = 0.601

            D3DMATERIAL7 mat{};
            mat.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
            mat.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
            mat.emissive = {0.15f, 0.05f, 0.0f, 0.0f};

            // Receiver at y=0.5 spanning x in [0..6], z in [-2..2].
            // Caster at x in [-3.5..-0.5], y=4.5 shadows receiver at x in [0.5..3.5], leaving x=5.0 lit.
            const MeshV112 litReceiver[4] = {
                {0.0f, 0.5f,  2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                {6.0f, 0.5f,  2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                {6.0f, 0.5f, -2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                {0.0f, 0.5f, -2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
            };
            const MeshV112 casterQuad[4] = {
                {-3.5f, 4.5f,  2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                {-0.5f, 4.5f,  2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                {-0.5f, 4.5f, -2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                {-3.5f, 4.5f, -2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
            };

            auto renderLitShadowPair = [&](bool lightingOn) {
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, const_cast<D3DMATRIX*>(&camView)) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, const_cast<D3DMATRIX*>(&camProj)) == kD3D_OK);
                EXPECT(dev->SetMaterial(&mat) == kD3D_OK);
                EXPECT(dev->SetLight(0u, &sun) == kD3D_OK);
                EXPECT(dev->LightEnable(0u, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, lightingOn ? TRUE : FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_AMBIENT, 0xFF333333u) == kD3D_OK); // ~0.20
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_NORMALIZENORMALS, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->SetTexture(1u, nullptr) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);

                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshV112*>(litReceiver), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshV112*>(casterQuad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);
            };

            uint32_t pxShadX = 0u, pxShadY = 0u;
            uint32_t pxLitX = 0u, pxLitY = 0u;
            worldToMainPixel(2.0f, 0.5f, 0.0f, pxShadX, pxShadY);
            worldToMainPixel(5.0f, 0.5f, 0.0f, pxLitX, pxLitY);

            // Strength = 1.0 on lit object: direct sun (0.601) is removed and ambient+emissive
            // (0.45, 0.35, 0.30) receives gentle 45% sky-occlusion dimming -> retains 55%:
            // (0.2475, 0.1925, 0.165) -> (63, 49, 42), preserving emissive tint and non-zero floor!
            renderLitShadowPair(true);
            uint8_t pxLitFull[4]{}, pxShadFull[4]{};
            EXPECT(readSurfacePx(mainRt, pxLitX, pxLitY, pxLitFull));
            EXPECT(readSurfacePx(mainRt, pxShadX, pxShadY, pxShadFull));
            EXPECT(PixelNear(pxLitFull, 255u, 243u, 230u, 255u, 6u));
            EXPECT(PixelNear(pxShadFull, 63u, 49u, 42u, 255u, 6u));
            EXPECT(pxShadFull[0] > pxShadFull[1] && pxShadFull[1] > pxShadFull[2]); // Emissive tint preserved!

            // Default Strength = 0.85 on lit object: direct sun scales by 0.15, ambient retains 61.75%:
            // (0.45*0.6175+0.0902, 0.35*0.6175+0.0902, 0.30*0.6175+0.0902) = (0.368, 0.306, 0.275) -> (94, 78, 70).
            shadowCfg.strength = 0.85f;
            backend->SetShadowsConfigOverride(true, shadowCfg);
            renderLitShadowPair(true);
            uint8_t pxShadDefault[4]{};
            EXPECT(readSurfacePx(mainRt, pxShadX, pxShadY, pxShadDefault));
            EXPECT(PixelNear(pxShadDefault, 94u, 78u, 70u, 255u, 8u));
            EXPECT(pxShadDefault[0] > pxShadFull[0] + 20u);
            EXPECT(pxShadDefault[0] < pxLitFull[0] - 140u);

            // Retail SoA high ambient (~0.5 / 0xFF7F7F7F) at default Strength = 0.85:
            // litTotal = saturate(0.498 + 0.601) = 1.0 (255),
            // shadowedTotal = 0.498 * 0.6175 + 0.601 * 0.15 = 0.398 (~101): deep contrast, never pitch black!
            {
                D3DMATERIAL7 highAmbMat = mat;
                highAmbMat.emissive = {0.0f, 0.0f, 0.0f, 0.0f};
                D3DLIGHT7 highAmbSun = sun;
                highAmbSun.dcvAmbient = {0.0f, 0.0f, 0.0f, 1.0f};

                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, const_cast<D3DMATRIX*>(&camView)) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, const_cast<D3DMATRIX*>(&camProj)) == kD3D_OK);
                EXPECT(dev->SetMaterial(&highAmbMat) == kD3D_OK);
                EXPECT(dev->SetLight(0u, &highAmbSun) == kD3D_OK);
                EXPECT(dev->LightEnable(0u, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_AMBIENT, 0xFF7F7F7Fu) == kD3D_OK); // ~0.498
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_NORMALIZENORMALS, TRUE) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshV112*>(litReceiver), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshV112*>(casterQuad), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                uint8_t pxHighAmbLit[4]{}, pxHighAmbShad[4]{};
                EXPECT(readSurfacePx(mainRt, pxLitX, pxLitY, pxHighAmbLit));
                EXPECT(readSurfacePx(mainRt, pxShadX, pxShadY, pxHighAmbShad));
                EXPECT(pxHighAmbLit[0] >= 248u);
                EXPECT(PixelNear(pxHighAmbShad, 101u, 101u, 101u, 255u, 8u));
                EXPECT(static_cast<int>(pxHighAmbLit[0]) - static_cast<int>(pxHighAmbShad[0]) >= 140);
            }

            // Unlit receiver at default Strength = 0.85 drops to ~42.2% (108), and at max Strength = 1.0
            // retains a readable 32% ambient floor (~82), never crushing to pitch black!
            renderLitShadowPair(false);
            uint8_t pxUnlitDefShad[4]{}, pxUnlitLit[4]{};
            EXPECT(readSurfacePx(mainRt, pxLitX, pxLitY, pxUnlitLit));
            EXPECT(readSurfacePx(mainRt, pxShadX, pxShadY, pxUnlitDefShad));
            EXPECT(pxUnlitLit[0] >= 250u);
            EXPECT(pxUnlitDefShad[0] >= 98u && pxUnlitDefShad[0] <= 118u);

            shadowCfg.strength = 1.0f;
            backend->SetShadowsConfigOverride(true, shadowCfg);
            renderLitShadowPair(false);
            uint8_t pxUnlitShad[4]{};
            EXPECT(readSurfacePx(mainRt, pxShadX, pxShadY, pxUnlitShad));
            EXPECT(pxUnlitShad[0] >= 74u && pxUnlitShad[0] <= 90u);
        }

        // -------------------------------------------------------------------
        // 2. P1-04: ProcessVertices Lighting Snapshot Invariance Across ApplyStateBlock
        // -------------------------------------------------------------------
        {
            ShadowsConfig shadowOff{};
            shadowOff.enabled = false;
            backend->SetShadowsConfigOverride(true, shadowOff);
            TerrainConfig noDetail{};
            noDetail.microDetail = false;
            backend->SetTerrainConfigOverride(true, noDetail);
            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));
            SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));

            D3DVERTEXBUFFERDESC srcDesc{sizeof(D3DVERTEXBUFFERDESC), 0u, 0x252u, 4u};
            D3DVERTEXBUFFERDESC dstDesc{sizeof(D3DVERTEXBUFFERDESC), kD3DVBCAPS_SYSTEMMEMORY, 0x2C4u, 4u};
            IDirect3DVertexBuffer7* srcVb = nullptr;
            IDirect3DVertexBuffer7* dstVb = nullptr;
            EXPECT(d3d->CreateVertexBuffer(&srcDesc, &srcVb, 0u) == kD3D_OK);
            EXPECT(d3d->CreateVertexBuffer(&dstDesc, &dstVb, 0u) == kD3D_OK);

            IDirectDrawSurface7* baseOpaqueTex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
            IDirectDrawSurface7* baseHalfAlphaTex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);

            if (srcVb && dstVb && baseOpaqueTex && baseHalfAlphaTex) {
                fillSolidArgb(baseOpaqueTex, 0xFFC8C8C8u);    // RGB=200, A=255
                fillSolidArgb(baseHalfAlphaTex, 0x80C8C8C8u); // RGB=200, A=128 (~0.502)

                void* rawSrc = nullptr;
                EXPECT(srcVb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY, &rawSrc, nullptr) == kD3D_OK);
                auto* sv = static_cast<TerrainV252*>(rawSrc);
                sv[0] = {-1.0f,  1.0f, 0.5f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f, 0.0f, 0.0f};
                sv[1] = { 1.0f,  1.0f, 0.5f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f, 1.0f, 0.0f};
                sv[2] = { 1.0f, -1.0f, 0.5f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 1.0f, 1.0f, 1.0f};
                sv[3] = {-1.0f, -1.0f, 0.5f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 1.0f, 0.0f, 1.0f};
                EXPECT(srcVb->Unlock() == kD3D_OK);

                // Record two state blocks simulating soa.exe 0x66C0CA between ProcessVertices (0x66C0A5)
                // and DrawIndexedPrimitiveVB (0x66C165): both turn LIGHTING OFF and corrupt Light 0 + AMBIENT,
                // while setting texture & blend states that MUST remain active after ApplyStateBlock.
                D3DLIGHT7 bogusBlueLight{};
                bogusBlueLight.dltType = kD3DLIGHT_DIRECTIONAL;
                bogusBlueLight.dcvDiffuse = {0.0f, 0.0f, 1.0f, 1.0f};
                bogusBlueLight.dvDirection = {0.0f, -1.0f, 0.0f};

                DWORD sbOpaque = 0u;
                EXPECT(dev->BeginStateBlock() == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_AMBIENT, 0x00000000u) == kD3D_OK);
                EXPECT(dev->SetLight(0u, &bogusBlueLight) == kD3D_OK);
                EXPECT(dev->LightEnable(0u, FALSE) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, baseOpaqueTex) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG2, kD3DTA_DIFFUSE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAOP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->EndStateBlock(&sbOpaque) == kD3D_OK);

                DWORD sbBlended = 0u;
                EXPECT(dev->BeginStateBlock() == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_AMBIENT, 0x00000000u) == kD3D_OK);
                EXPECT(dev->SetLight(0u, &bogusBlueLight) == kD3D_OK);
                EXPECT(dev->LightEnable(0u, FALSE) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, baseHalfAlphaTex) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG2, kD3DTA_DIFFUSE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAOP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_SRCBLEND, kD3DBLEND_SRCALPHA) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_DESTBLEND, kD3DBLEND_INVSRCALPHA) == kD3D_OK);
                EXPECT(dev->EndStateBlock(&sbBlended) == kD3D_OK);

                // Configure genuine terrain lighting at ProcessVertices time.
                D3DMATERIAL7 whiteMat{};
                whiteMat.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
                whiteMat.ambient = {1.0f, 1.0f, 1.0f, 1.0f};

                D3DLIGHT7 warmSun{};
                warmSun.dltType = kD3DLIGHT_DIRECTIONAL;
                warmSun.dcvDiffuse = {0.8f, 0.4f, 0.2f, 1.0f};
                warmSun.dvDirection = {0.0f, -1.0f, 0.0f}; // NdotL = 1.0

                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                EXPECT(dev->SetMaterial(&whiteMat) == kD3D_OK);
                EXPECT(dev->SetLight(0u, &warmSun) == kD3D_OK);
                EXPECT(dev->LightEnable(0u, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_NORMALIZENORMALS, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_AMBIENT, 0xFF333333u) == kD3D_OK); // ~0.2
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE) == kD3D_OK);

                EXPECT(dstVb->ProcessVertices(
                    kD3DVOP_TRANSFORM | kD3DVOP_LIGHT | kD3DVOP_CLIP, 0u, 4u, srcVb, 0u, dev, 0u
                ) == kD3D_OK);

                // Verify ProcessVerticesLink recorded the lighting snapshot accurately.
                ProcessVerticesLink link{};
                EXPECT(Dx7VertexBuffer::FromInterface(dstVb)->AcquireProcessVerticesLink(link));
                EXPECT(link.hasLightingSnapshot);
                EXPECT(link.lightingEnable == TRUE);
                EXPECT(link.normalizeNormals == TRUE);
                EXPECT(link.ambient == 0xFF333333u);
                EXPECT((link.lightSetMask & 1u) != 0u && (link.lightEnabledMask & 1u) != 0u);
                EXPECT(std::fabs(link.lights[0].dcvDiffuse.r - 0.8f) < 1e-5f);
                if (link.srcVb) link.srcVb->Release();

                // Apply sbOpaque (clobbers LIGHTING=FALSE, AMBIENT=0, disables Light 0) before draw!
                EXPECT(dev->ApplyStateBlock(sbOpaque) == kD3D_OK);
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitiveVB(
                    kD3DPT_TRIANGLELIST, dstVb, 0u, 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                // Expected lit color: base(200) * (0.2 + 0.8, 0.2 + 0.4, 0.2 + 0.2) = (200, 120, 80).
                uint8_t pxPvOpaque[4]{};
                EXPECT(readSurfacePx(mainRt, 64u, 64u, pxPvOpaque));
                EXPECT(PixelNear(pxPvOpaque, 200u, 120u, 80u, 255u, 5u));

                // Apply sbBlended (also clobbers LIGHTING=FALSE, binds half-alpha texture + alpha blend):
                // Must preserve restored lighting AND live texture/blend states from ApplyStateBlock!
                EXPECT(dev->ApplyStateBlock(sbBlended) == kD3D_OK);
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET, 0xFF0000C8u, 1.0f, 0u) == kD3D_OK); // BG=(0,0,200)
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitiveVB(
                    kD3DPT_TRIANGLELIST, dstVb, 0u, 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                // Expected blended color: 0.502*(200,120,80) + 0.498*(0,0,200) ~= (100, 60, 140),
                // alpha = 0.502*0.502 + 0.498*1.0 ~= 0.750 -> 191.
                uint8_t pxPvBlended[4]{};
                EXPECT(readSurfacePx(mainRt, 64u, 64u, pxPvBlended));
                EXPECT(PixelNear(pxPvBlended, 100u, 60u, 140u, 191u, 6u));

                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->DeleteStateBlock(sbBlended) == kD3D_OK);
                EXPECT(dev->DeleteStateBlock(sbOpaque) == kD3D_OK);
            }

            if (baseHalfAlphaTex) baseHalfAlphaTex->Release();
            if (baseOpaqueTex) baseOpaqueTex->Release();
            if (dstVb) dstVb->Release();
            if (srcVb) srcVb->Release();
        }

        // -------------------------------------------------------------------
        // 3. P1-06: Strict Terrain Classification under LandscapeTerrain &
        //    Alpha-Test + Alpha-Blend Foliage Casters vs Non-Z-Writing / Pure Blend Exclusions
        // -------------------------------------------------------------------
        {
            ShadowsConfig shadowCfg{};
            shadowCfg.enabled = true;
            shadowCfg.resolution = 1024u;
            shadowCfg.cascade0Distance = 18.0f;
            shadowCfg.cascade1Distance = 55.0f;
            shadowCfg.cascade2Distance = 135.0f;
            shadowCfg.softness = 0.65f;
            shadowCfg.strength = 0.85f;
            backend->SetShadowsConfigOverride(true, shadowCfg);

            TerrainConfig detailOn{};
            detailOn.microDetail = true;
            detailOn.microDetailStrength = 0.25f;
            detailOn.microNormalStrength = 0.0f;
            detailOn.microDetailScale = 1.6f;
            detailOn.microDetailFadeStart = 100.0f;
            detailOn.microDetailFadeEnd = 150.0f;
            backend->SetTerrainConfigOverride(true, detailOn);

            IDirectDrawSurface7* terrainBaseTex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
            IDirectDrawSurface7* stockBlobTex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
            IDirectDrawSurface7* propGrayTex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
            IDirectDrawSurface7* foliageTex = createSurface(16u, 16u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);

            D3DVERTEXBUFFERDESC srcDesc{sizeof(D3DVERTEXBUFFERDESC), 0u, 0x252u, 4u};
            D3DVERTEXBUFFERDESC dstDesc{sizeof(D3DVERTEXBUFFERDESC), kD3DVBCAPS_SYSTEMMEMORY, 0x2C4u, 4u};
            IDirect3DVertexBuffer7* terrainSrcVb = nullptr;
            IDirect3DVertexBuffer7* terrainDstVb = nullptr;
            EXPECT(d3d->CreateVertexBuffer(&srcDesc, &terrainSrcVb, 0u) == kD3D_OK);
            EXPECT(d3d->CreateVertexBuffer(&dstDesc, &terrainDstVb, 0u) == kD3D_OK);

            if (terrainBaseTex && stockBlobTex && propGrayTex && foliageTex && terrainSrcVb && terrainDstVb) {
                fillSolidArgb(terrainBaseTex, 0xFFF0F0F0u);
                fillSolidArgb(stockBlobTex, 0xFF202020u);
                fillSolidArgb(propGrayTex, 0xFFA0A0A0u);
                {
                    DDSURFACEDESC2 ld{};
                    ld.dwSize = sizeof(ld);
                    EXPECT(foliageTex->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
                    for (DWORD y = 0u; y < ld.dwHeight; ++y) {
                        auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch);
                        // Top half opaque green (A=255), bottom half transparent (A=0).
                        const uint32_t color = (y < ld.dwHeight / 2u) ? 0xFF20A020u : 0x0020A020u;
                        for (DWORD x = 0u; x < ld.dwWidth; ++x) {
                            row[x] = color;
                        }
                    }
                    EXPECT(foliageTex->Unlock(nullptr) == kDD_OK);
                }

                void* pSrc = nullptr;
                EXPECT(terrainSrcVb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY, &pSrc, nullptr) == kD3D_OK);
                auto* tv = static_cast<TerrainV252*>(pSrc);
                tv[0] = {-14.0f, 0.0f,  14.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f, 0.0f, 0.0f};
                tv[1] = { 14.0f, 0.0f,  14.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f, 1.0f, 0.0f};
                tv[2] = { 14.0f, 0.0f, -14.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 1.0f, 1.0f, 1.0f};
                tv[3] = {-14.0f, 0.0f, -14.0f, 0.0f, 1.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 1.0f, 0.0f, 1.0f};
                EXPECT(terrainSrcVb->Unlock() == kD3D_OK);

                D3DLIGHT7 sun{};
                sun.dltType = kD3DLIGHT_DIRECTIONAL;
                sun.dcvDiffuse = {1.0f, 1.0f, 1.0f, 1.0f};
                sun.dcvAmbient = {0.2f, 0.2f, 0.2f, 1.0f};
                sun.dvDirection = {0.70710678f, -0.70710678f, 0.0f};

                auto setupMissionCamAndSun = [&]() {
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, const_cast<D3DMATRIX*>(&camView)) == kD3D_OK);
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, const_cast<D3DMATRIX*>(&camProj)) == kD3D_OK);
                    EXPECT(dev->SetLight(0u, &sun) == kD3D_OK);
                    EXPECT(dev->LightEnable(0u, TRUE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE) == kD3D_OK);
                };

                auto drawTerrainPv = [&]() {
                    EXPECT(terrainDstVb->ProcessVertices(kD3DVOP_TRANSFORM, 0u, 4u, terrainSrcVb, 0u, dev, 0u) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, terrainBaseTex) == kD3D_OK);
                    EXPECT(dev->SetTexture(1u, stockBlobTex) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_MODULATE2X) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLORARG2, kD3DTA_CURRENT) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitiveVB(
                        kD3DPT_TRIANGLELIST, terrainDstVb, 0u, 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                    EXPECT(dev->SetTexture(1u, nullptr) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                };

                // 3A: Non-terrain 0x112 prop drawn WHILE PassTag::LandscapeTerrain is active
                // MUST cast shadow onto terrain (not misclassified as terrain!).
                const MeshV112 propUnderLandscape[4] = {
                    {-4.0f, 4.0f,  2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                    {-1.0f, 4.0f,  2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                    {-1.0f, 4.0f, -2.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                    {-4.0f, 4.0f, -2.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                };

                SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
                setupMissionCamAndSun();
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
                drawTerrainPv();
                // Keep PassTag::LandscapeTerrain active while drawing 0x112 prop!
                EXPECT(dev->SetTexture(0u, propGrayTex) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshV112*>(propUnderLandscape), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
                EXPECT(dev->EndScene() == kD3D_OK);

                uint32_t pxShadX = 0u, pxShadY = 0u, pxLitX = 0u, pxLitY = 0u;
                worldToMainPixel(1.5f, 0.0f, 0.0f, pxShadX, pxShadY);
                worldToMainPixel(6.0f, 0.0f, 0.0f, pxLitX, pxLitY);
                uint8_t pxShadProp[4]{}, pxLitProp[4]{};
                EXPECT(readSurfacePx(mainRt, pxShadX, pxShadY, pxShadProp));
                EXPECT(readSurfacePx(mainRt, pxLitX, pxLitY, pxLitProp));
                EXPECT(pxLitProp[0] >= 220u);
                EXPECT(pxShadProp[0] >= 55u && pxShadProp[0] <= 125u);

                // Also verify a Z-up 0x112 prop under PassTag::LandscapeTerrain does NOT receive terrain micro-detail!
                {
                    const D3DMATRIX zUpView = MakeLookAtLhForTest(0.0f, 0.0f, 12.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
                    const MeshV112 zUpProp[4] = {
                        {-60.0f,  60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
                        { 60.0f,  60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f},
                        { 60.0f, -60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f},
                        {-60.0f, -60.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f},
                    };
                    ShadowsConfig sOff{};
                    sOff.enabled = false;
                    backend->SetShadowsConfigOverride(true, sOff);
                    SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, const_cast<D3DMATRIX*>(&zUpView)) == kD3D_OK);
                    EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                    EXPECT(dev->BeginScene() == kD3D_OK);
                    SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
                    EXPECT(dev->SetTexture(0u, propGrayTex) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshV112*>(zUpProp), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                    SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
                    EXPECT(dev->EndScene() == kD3D_OK);

                    std::vector<uint8_t> imgProp;
                    uint32_t rw = 0u, rh = 0u;
                    EXPECT(readSurfaceImage(mainRt, imgProp, rw, rh));
                    const RegionStats stProp = computeChannelStats(imgProp, rw, 16u, 16u, 112u, 112u, 0u);
                    EXPECT(stProp.stddev < 0.05);
                    EXPECT(stProp.minVal == 160u && stProp.maxVal == 160u);
                    backend->SetShadowsConfigOverride(true, shadowCfg);
                }

                // 3B & 3C: Alpha-tested foliage WITH ALPHABLENDENABLE=TRUE casts shadow on opaque half only;
                // pure alpha-blended FX (ALPHABLENDENABLE=TRUE, ALPHATESTENABLE=FALSE) and non-Z-writing
                // quads (ZWRITEENABLE=FALSE) are excluded from shadow casters!
                const MeshV112 foliageBlendCaster[4] = {
                    {-4.0f, 4.0f,  4.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                    {-1.0f, 4.0f,  4.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                    {-1.0f, 4.0f, -4.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                    {-4.0f, 4.0f, -4.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                };
                const MeshV112 pureBlendFx[4] = {
                    {-9.0f, 4.0f,  4.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                    {-6.0f, 4.0f,  4.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                    {-6.0f, 4.0f,  0.5f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                    {-9.0f, 4.0f,  0.5f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                };
                const MeshV112 noZWriteAlphaTest[4] = {
                    {-9.0f, 4.0f, -0.5f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f},
                    {-6.0f, 4.0f, -0.5f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
                    {-6.0f, 4.0f, -4.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f},
                    {-9.0f, 4.0f, -4.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                };

                SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
                setupMissionCamAndSun();
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);

                SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
                drawTerrainPv();
                SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));

                // Foliage caster with BOTH ALPHABLENDENABLE=TRUE and ALPHATESTENABLE=TRUE.
                EXPECT(dev->SetTexture(0u, foliageTex) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAOP, kD3DTOP_SELECTARG1) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_ALPHAARG1, kD3DTA_TEXTURE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_SRCBLEND, kD3DBLEND_SRCALPHA) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_DESTBLEND, kD3DBLEND_INVSRCALPHA) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHAFUNC, kD3DCMP_GREATER) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHAREF, 128u) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshV112*>(foliageBlendCaster), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);

                // Pure alpha-blended FX (ALPHATESTENABLE=FALSE): excluded from casters!
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, propGrayTex) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshV112*>(pureBlendFx), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);

                // Non-Z-writing alpha-tested quad (ZWRITEENABLE=FALSE): excluded from casters!
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->DrawIndexedPrimitive(
                    kD3DPT_TRIANGLELIST, 0x112u, const_cast<MeshV112*>(noZWriteAlphaTest), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);

                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                uint32_t pxFolOpX = 0u, pxFolOpY = 0u;
                uint32_t pxFolTrX = 0u, pxFolTrY = 0u;
                uint32_t pxFxX = 0u, pxFxY = 0u;
                uint32_t pxNoZWX = 0u, pxNoZWY = 0u;
                worldToMainPixel(1.5f, 0.0f,  2.0f, pxFolOpX, pxFolOpY);
                worldToMainPixel(1.5f, 0.0f, -2.0f, pxFolTrX, pxFolTrY);
                worldToMainPixel(-3.5f, 0.0f,  2.0f, pxFxX, pxFxY);
                worldToMainPixel(-3.5f, 0.0f, -2.0f, pxNoZWX, pxNoZWY);

                uint8_t pxFolOp[4]{}, pxFolTr[4]{}, pxFx[4]{}, pxNoZW[4]{};
                EXPECT(readSurfacePx(mainRt, pxFolOpX, pxFolOpY, pxFolOp));
                EXPECT(readSurfacePx(mainRt, pxFolTrX, pxFolTrY, pxFolTr));
                EXPECT(readSurfacePx(mainRt, pxFxX, pxFxY, pxFx));
                EXPECT(readSurfacePx(mainRt, pxNoZWX, pxNoZWY, pxNoZW));

                EXPECT(pxFolOp[0] >= 55u && pxFolOp[0] <= 125u); // Alpha-test + blend opaque half casts shadow!
                EXPECT(pxFolTr[0] >= 220u);                      // Alpha-discarded half stays lit!
                EXPECT(pxFx[0] >= 210u);                         // Pure blended FX excluded from casters!
                EXPECT(pxNoZW[0] >= 210u);                       // Non-Z-writing quad excluded from casters!
            }

            if (terrainDstVb) terrainDstVb->Release();
            if (terrainSrcVb) terrainSrcVb->Release();
            if (foliageTex) foliageTex->Release();
            if (propGrayTex) propGrayTex->Release();
            if (stockBlobTex) stockBlobTex->Release();
            if (terrainBaseTex) terrainBaseTex->Release();
        }

        // -------------------------------------------------------------------
        // 4. P1-07: Per-Octave Nyquist Micro-Detail Attenuation on Grazing / High-Footprint Terrain
        // -------------------------------------------------------------------
        {
            ShadowsConfig shadowOff{};
            shadowOff.enabled = false;
            backend->SetShadowsConfigOverride(true, shadowOff);
            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));

            // Set fadeStart/fadeEnd very far so distFade == 1.0 everywhere, isolating pure
            // screen-derivative Nyquist attenuation from camera-distance fade.
            TerrainConfig nyqCfg{};
            nyqCfg.microDetail = true;
            nyqCfg.microDetailStrength = 0.28f;
            nyqCfg.microNormalStrength = 0.22f;
            nyqCfg.microDetailScale = 1.6f;
            nyqCfg.microDetailFadeStart = 200.0f;
            nyqCfg.microDetailFadeEnd = 300.0f;
            backend->SetTerrainConfigOverride(true, nyqCfg);

            IDirectDrawSurface7* baseGrayTex = createSurface(8u, 8u, kDDSCAPS_TEXTURE, PixelFormat::A8R8G8B8);
            if (baseGrayTex) {
                fillSolidArgb(baseGrayTex, 0xFFA0A0A0u); // 160 gray

                D3DLIGHT7 zUpSun{};
                zUpSun.dltType = kD3DLIGHT_DIRECTIONAL;
                zUpSun.dcvDiffuse = {1.0f, 1.0f, 1.0f, 1.0f};
                zUpSun.dvDirection = {0.60f, 0.30f, -0.7416198f};

                const TerrainV252 wideGround[4] = {
                    {-180.0f,  180.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f, 0.0f, 0.0f},
                    { 180.0f,  180.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f, 1.0f, 0.0f},
                    { 180.0f, -180.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f, 1.0f, 1.0f},
                    {-180.0f, -180.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f, 0.0f, 1.0f},
                };

                auto renderGroundView = [&](const D3DMATRIX& viewMat, std::vector<uint8_t>& outImg, uint32_t& outW, uint32_t& outH) {
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_WORLD, const_cast<D3DMATRIX*>(&idMat)) == kD3D_OK);
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_VIEW, const_cast<D3DMATRIX*>(&viewMat)) == kD3D_OK);
                    EXPECT(dev->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, const_cast<D3DMATRIX*>(&camProj)) == kD3D_OK);
                    EXPECT(dev->SetLight(0u, &zUpSun) == kD3D_OK);
                    EXPECT(dev->LightEnable(0u, TRUE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                    EXPECT(dev->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE) == kD3D_OK);

                    EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                    EXPECT(dev->BeginScene() == kD3D_OK);
                    SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
                    EXPECT(dev->SetTexture(0u, baseGrayTex) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_SELECTARG1) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE) == kD3D_OK);
                    EXPECT(dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                    EXPECT(dev->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST, 0x252u, const_cast<TerrainV252*>(wideGround), 4u, const_cast<WORD*>(quadIdx), 6u, 0u) == kD3D_OK);
                    EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                    SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
                    EXPECT(dev->EndScene() == kD3D_OK);
                    EXPECT(readSurfaceImage(mainRt, outImg, outW, outH));
                };

                std::vector<uint8_t> imgLowFp, imgMidFp, imgHighFp, imgGrazing;
                uint32_t rw = 0u, rh = 0u;

                // Low-footprint top-down (camZ=10 -> footprint ~= 0.090, footprint*freq0 ~= 0.144 -> nyq0 == 1.0).
                renderGroundView(MakeLookAtLhForTest(0.0f, 0.0f, 10.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f), imgLowFp, rw, rh);
                const RegionStats stLowFp = computeChannelStats(imgLowFp, rw, 16u, 16u, 112u, 112u, 0u);
                EXPECT(stLowFp.stddev >= 5.0);

                // Mid-footprint top-down (camZ=30, distFade == 1.0, footprint ~= 0.271 -> nyq0 ~= 0.40, nyq1=nyq2=0).
                renderGroundView(MakeLookAtLhForTest(0.0f, 0.0f, 30.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f), imgMidFp, rw, rh);
                const RegionStats stMidFp = computeChannelStats(imgMidFp, rw, 32u, 32u, 96u, 96u, 0u);
                EXPECT(stMidFp.stddev > 0.5 && stMidFp.stddev < stLowFp.stddev * 0.75);

                // High-footprint top-down (camZ=80, distFade == 1.0, footprint ~= 0.722, footprint*freq0 ~= 1.155 > 0.65 -> all octaves 0).
                renderGroundView(MakeLookAtLhForTest(0.0f, 0.0f, 80.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f), imgHighFp, rw, rh);
                const RegionStats stHighFp = computeChannelStats(imgHighFp, rw, 32u, 32u, 96u, 96u, 0u);
                EXPECT(stHighFp.stddev < 0.05);
                EXPECT(stHighFp.minVal == 160u && stHighFp.maxVal == 160u);

                // Grazing-angle view across flat terrain (all visible rows inside fadeStart=200 so distFade==1.0):
                // Lower screen rows (near ground, small ddy(worldPos.xy)) stay detailed, while upper grazing rows
                // (stretched ddy(worldPos.xy)) smoothly attenuate via Nyquist filter!
                renderGroundView(MakeLookAtLhForTest(0.0f, -12.0f, 2.5f, 0.0f, 10.0f, 0.0f, 0.0f, 0.0f, 1.0f), imgGrazing, rw, rh);
                const RegionStats stNearBand = computeChannelStats(imgGrazing, rw, 16u, 96u, 112u, 124u, 0u);
                const RegionStats stGrazingBand = computeChannelStats(imgGrazing, rw, 16u, 60u, 112u, 72u, 0u);
                EXPECT(stNearBand.stddev >= 4.0);
                EXPECT(stGrazingBand.stddev < stNearBand.stddev * 0.5);
            }

            if (baseGrayTex) baseGrayTex->Release();
        }
    }

    if (dev) EXPECT(dev->Release() == 0u);
    if (mainZ) mainZ->Release();
    if (mainRt) mainRt->Release();
    if (d3d) d3d->Release();
    dd7->Release();

    ResetBridgeState();

    EXPECT(Dx7Direct3DDevice::GetLiveDeviceCount() == baselineDevs);
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurfs);
    EXPECT(Dx7VertexBuffer::GetLiveVertexBufferCount() == baselineVbs);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

// ---------------------------------------------------------------------------
// S2-12: Concurrent LoadThread DXATextureRender Strategy 0 RTT Self-Test +
// Z-less RTT + Main-Thread Loading Screen Render & Present (WARP D3D11)
// ---------------------------------------------------------------------------

void TestS212ConcurrentLoadThreadRttSelfTest() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    const int64_t baselineDevs = Dx7Direct3DDevice::GetLiveDeviceCount();
    const int64_t baselineSurfs = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    ResetBridgeState();

    HiddenTestWindow win;
    EXPECT(win.Create(128, 96));
    if (!win.hwnd) return;

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.debugLayer = false;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);

    EXPECT(dd7->SetCooperativeLevel(win.hwnd, 0x0080u) == kDD_OK);
    EXPECT(dd7->SetCooperativeLevel(win.hwnd, 0x0808u) == kDD_OK);

    auto createSurf = [&](DWORD w, DWORD h, DWORD caps, PixelFormat fmt) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 d{};
        d.dwSize = sizeof(d);
        d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        d.ddsCaps.dwCaps = caps;
        d.dwWidth = w;
        d.dwHeight = h;
        d.ddpfPixelFormat = MakePixelFormat(fmt);
        IDirectDrawSurface7* s = nullptr;
        EXPECT(dd7->CreateSurface(&d, &s, nullptr) == kDD_OK);
        return s;
    };

    DDSURFACEDESC2 priDesc{};
    priDesc.dwSize = sizeof(priDesc);
    priDesc.dwFlags = kDDSD_CAPS;
    priDesc.ddsCaps.dwCaps = kDDSCAPS_PRIMARYSURFACE;
    IDirectDrawSurface7* primary = nullptr;
    EXPECT(dd7->CreateSurface(&priDesc, &primary, nullptr) == kDD_OK);

    IDirectDrawClipper* clipper = nullptr;
    EXPECT(dd7->CreateClipper(0, &clipper, nullptr) == kDD_OK);
    if (primary && clipper) {
        EXPECT(clipper->SetHWnd(0, win.hwnd) == kDD_OK);
        EXPECT(primary->SetClipper(clipper) == kDD_OK);
        clipper->Release();
    }

    constexpr uint32_t kMainW = 128u;
    constexpr uint32_t kMainH = 96u;
    IDirectDrawSurface7* mainRt = createSurf(kMainW, kMainH, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainZ = createSurf(kMainW, kMainH, kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY, PixelFormat::Z16);
    if (mainRt && mainZ) {
        EXPECT(mainRt->AddAttachedSurface(mainZ) == kDD_OK);
    }

    IDirect3D7* d3d = nullptr;
    EXPECT(dd7->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

    IDirect3DDevice7* dev = nullptr;
    if (d3d && mainRt) {
        EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRt, &dev) == kD3D_OK);
    }

    D3D11Backend* backend = ddImpl->GetD3D11Backend();
    EXPECT(backend != nullptr && backend->IsInitialized() && backend->IsMultithreadProtected());

    struct V044 {
        float x, y, z, rhw;
        DWORD diffuse;
    };

    if (dev && backend && primary && mainRt) {
        // 1. Verify Z-less RTT (no attached Z-buffer) works cleanly alongside Strategy 0 RTT.
        {
            IDirectDrawSurface7* zlessRtt = createSurf(
                64u, 64u, kDDSCAPS_TEXTURE | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY, PixelFormat::A8R8G8B8
            );
            if (zlessRtt) {
                IDirectDrawSurface7* saved = nullptr;
                EXPECT(dev->GetRenderTarget(&saved) == kD3D_OK && saved == mainRt);
                EXPECT(dev->SetRenderTarget(zlessRtt, 0u) == kD3D_OK);
                EXPECT(dev->Clear(0u, nullptr, kD3DCLEAR_TARGET, 0xFF102030u, 1.0f, 0u) == kD3D_OK);
                EXPECT(dev->BeginScene() == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE) == kD3D_OK);
                EXPECT(dev->SetTexture(0u, nullptr) == kD3D_OK);
                EXPECT(dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE) == kD3D_OK);
                const V044 tri[3] = {
                    {32.0f,  8.0f, 0.5f, 1.0f, 0xFF20E040u},
                    {56.0f, 56.0f, 0.5f, 1.0f, 0xFF20E040u},
                    { 8.0f, 56.0f, 0.5f, 1.0f, 0xFF20E040u},
                };
                EXPECT(dev->DrawPrimitive(kD3DPT_TRIANGLELIST, 0x044u, const_cast<V044*>(tri), 3u, 0u) == kD3D_OK);
                EXPECT(dev->EndScene() == kD3D_OK);

                DDSURFACEDESC2 ld{};
                ld.dwSize = sizeof(ld);
                EXPECT(zlessRtt->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_READONLY | kDDLOCK_NOSYSLOCK, nullptr) == kDD_OK);
                const auto* base = static_cast<const uint8_t*>(ld.lpSurface);
                const uint32_t centerPx = *reinterpret_cast<const uint32_t*>(base + 32 * ld.lPitch + 32 * 4);
                const uint32_t cornerPx = *reinterpret_cast<const uint32_t*>(base + 2 * ld.lPitch + 2 * 4);
                EXPECT(centerPx == 0xFF20E040u);
                EXPECT(cornerPx == 0xFF102030u);
                EXPECT(zlessRtt->Unlock(nullptr) == kDD_OK);

                EXPECT(dev->SetRenderTarget(saved, 0u) == kD3D_OK);
                if (saved) saved->Release();
                zlessRtt->Release();
            }
        }

        // 2. Concurrent LoadThread DXATextureRender Strategy 0 RTT self-test while main thread
        //    renders & presents loading-screen frames onto the DXGI swapchain.
        RECT clientRc{};
        EXPECT(GetClientRect(win.hwnd, &clientRc) != FALSE);
        POINT tl{clientRc.left, clientRc.top};
        POINT br{clientRc.right, clientRc.bottom};
        ClientToScreen(win.hwnd, &tl);
        ClientToScreen(win.hwnd, &br);
        RECT screenDst{tl.x, tl.y, br.x, br.y};
        RECT srcRc{0, 0, static_cast<LONG>(kMainW), static_cast<LONG>(kMainH)};

        constexpr int kWorkerIterations = 12;
        const uint64_t bgRbBefore = backend->GetStats().backgroundThreadReadbacks;

        std::atomic<bool> workerDone{false};
        std::atomic<int> workerErrors{0};
        std::atomic<int> workerSuccesses{0};
        std::atomic<int> mainErrors{0};
        std::atomic<int> mainFrames{0};

        std::thread loadThread([&]() {
            static constexpr uint32_t kTriColors[4] = {
                0xFFE030A0u,
                0xFF30E050u,
                0xFFFF9010u,
                0xFF40D0FFu,
            };

            for (int iter = 0; iter < kWorkerIterations; ++iter) {
                DDSURFACEDESC2 rttDesc{};
                rttDesc.dwSize = sizeof(rttDesc);
                rttDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                rttDesc.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY;
                rttDesc.dwWidth = 128u;
                rttDesc.dwHeight = 128u;
                rttDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);

                DDSURFACEDESC2 zDesc{};
                zDesc.dwSize = sizeof(zDesc);
                zDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                zDesc.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY;
                zDesc.dwWidth = 128u;
                zDesc.dwHeight = 128u;
                zDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::Z16);

                IDirectDrawSurface7* rtt = nullptr;
                IDirectDrawSurface7* rttZ = nullptr;
                if (dd7->CreateSurface(&rttDesc, &rtt, nullptr) != kDD_OK || !rtt ||
                    dd7->CreateSurface(&zDesc, &rttZ, nullptr) != kDD_OK || !rttZ) {
                    workerErrors.fetch_add(1);
                    if (rttZ) rttZ->Release();
                    if (rtt) rtt->Release();
                    continue;
                }

                if (rtt->AddAttachedSurface(rttZ) != kDD_OK) {
                    workerErrors.fetch_add(1);
                    rttZ->Release();
                    rtt->Release();
                    continue;
                }

                IDirectDrawSurface7* savedRt = nullptr;
                if (dev->GetRenderTarget(&savedRt) != kD3D_OK || !savedRt) {
                    workerErrors.fetch_add(1);
                    rttZ->Release();
                    rtt->Release();
                    continue;
                }

                const uint32_t expectedTriColor = kTriColors[iter & 3];
                const uint32_t expectedClearColor = 0xFF102030u;

                bool ok = true;
                if (dev->SetRenderTarget(rtt, 0u) != kD3D_OK) ok = false;
                if (ok && dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, expectedClearColor, 1.0f, 0u) != kD3D_OK) {
                    ok = false;
                }
                if (ok && dev->BeginScene() != kD3D_OK) ok = false;
                if (ok) {
                    dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
                    dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
                    dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
                    dev->SetRenderState(kD3DRENDERSTATE_ZFUNC, kD3DCMP_LESSEQUAL);
                    dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
                    dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
                    dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE);
                    dev->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
                    dev->SetTexture(0u, nullptr);
                    dev->SetTexture(1u, nullptr);
                    dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);
                    dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

                    const V044 tri[3] = {
                        { 64.0f,  16.0f, 0.5f, 1.0f, expectedTriColor},
                        {112.0f, 112.0f, 0.5f, 1.0f, expectedTriColor},
                        { 16.0f, 112.0f, 0.5f, 1.0f, expectedTriColor},
                    };
                    if (dev->DrawPrimitive(kD3DPT_TRIANGLELIST, 0x044u, const_cast<V044*>(tri), 3u, 0u) != kD3D_OK) {
                        ok = false;
                    }
                    if (dev->EndScene() != kD3D_OK) {
                        ok = false;
                    }
                }

                // Exercise both Lock-before-restore (even iterations) and restore-before-Lock (odd iterations).
                const bool restoreBeforeLock = ((iter & 1) != 0);
                if (restoreBeforeLock) {
                    if (dev->SetRenderTarget(savedRt, 0u) != kD3D_OK) ok = false;
                }

                if (ok) {
                    DDSURFACEDESC2 ld{};
                    ld.dwSize = sizeof(ld);
                    // Exact soa.exe 0x64DAA5 Lock flags: DDLOCK_WAIT | DDLOCK_READONLY | DDLOCK_NOSYSLOCK (0x811).
                    if (rtt->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_READONLY | kDDLOCK_NOSYSLOCK, nullptr) != kD3D_OK) {
                        ok = false;
                    } else {
                        const auto* base = static_cast<const uint8_t*>(ld.lpSurface);
                        const uint32_t centerPx = *reinterpret_cast<const uint32_t*>(base + 64 * ld.lPitch + 64 * 4);
                        const uint32_t cornerPx = *reinterpret_cast<const uint32_t*>(base + 2 * ld.lPitch + 2 * 4);
                        if (centerPx != expectedTriColor || cornerPx != expectedClearColor) {
                            ok = false;
                        }
                        if (rtt->Unlock(nullptr) != kD3D_OK) {
                            ok = false;
                        }
                    }
                }

                if (!restoreBeforeLock) {
                    if (dev->SetRenderTarget(savedRt, 0u) != kD3D_OK) ok = false;
                }

                savedRt->Release();
                rttZ->Release();
                rtt->Release();

                if (ok) {
                    workerSuccesses.fetch_add(1);
                } else {
                    workerErrors.fetch_add(1);
                }
            }

            workerDone.store(true, std::memory_order_release);
        });

        // Main render thread concurrently draws loading screen frames & presents on swapchain.
        const V044 loadingBarQuad[6] = {
            {32.0f, 40.0f, 0.5f, 1.0f, 0xFFFFFF00u},
            {96.0f, 40.0f, 0.5f, 1.0f, 0xFFFFFF00u},
            {96.0f, 56.0f, 0.5f, 1.0f, 0xFFFFFF00u},
            {32.0f, 40.0f, 0.5f, 1.0f, 0xFFFFFF00u},
            {96.0f, 56.0f, 0.5f, 1.0f, 0xFFFFFF00u},
            {32.0f, 56.0f, 0.5f, 1.0f, 0xFFFFFF00u},
        };

        while (!workerDone.load(std::memory_order_acquire) || mainFrames.load() < 4) {
            bool frameOk = true;
            if (dev->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF0040C0u, 1.0f, 0u) != kD3D_OK) {
                frameOk = false;
            }
            if (frameOk && dev->BeginScene() != kD3D_OK) {
                frameOk = false;
            }
            if (frameOk) {
                dev->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
                dev->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
                dev->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
                dev->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
                dev->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
                dev->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE);
                dev->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
                dev->SetTexture(0u, nullptr);
                dev->SetTexture(1u, nullptr);
                dev->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);
                dev->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);
                if (dev->DrawPrimitive(kD3DPT_TRIANGLELIST, 0x044u, const_cast<V044*>(loadingBarQuad), 6u, 0u) != kD3D_OK) {
                    frameOk = false;
                }
                if (dev->EndScene() != kD3D_OK) {
                    frameOk = false;
                }
            }
            if (frameOk && primary->Blt(&screenDst, mainRt, &srcRc, kDDBLT_WAIT | kDDBLT_DDFX, nullptr) != kDD_OK) {
                frameOk = false;
            }

            if (frameOk && (mainFrames.load() % 3 == 0)) {
                std::vector<uint8_t> rb;
                uint32_t rw = 0u, rh = 0u;
                if (!backend->ReadbackSwapChainBackBuffer(rb, rw, rh) || rw != kMainW || rh != kMainH) {
                    frameOk = false;
                } else {
                    if (!PixelNear(&rb[(48 * rw + 64) * 4], 255u, 255u, 0u, 255u) ||
                        !PixelNear(&rb[(8 * rw + 8) * 4], 0u, 64u, 192u, 255u)) {
                        frameOk = false;
                    }
                }
            }

            if (!frameOk) {
                mainErrors.fetch_add(1);
            }
            mainFrames.fetch_add(1);
        }

        loadThread.join();

        EXPECT(workerErrors.load() == 0);
        EXPECT(workerSuccesses.load() == kWorkerIterations);
        EXPECT(mainErrors.load() == 0);
        EXPECT(mainFrames.load() >= 4);
        EXPECT(backend->GetStats().backgroundThreadReadbacks >= bgRbBefore + static_cast<uint64_t>(kWorkerIterations));
    }

    if (dev) EXPECT(dev->Release() == 0u);
    if (mainZ) mainZ->Release();
    if (mainRt) mainRt->Release();
    if (primary) primary->Release();
    if (d3d) d3d->Release();
    dd7->Release();

    ResetBridgeState();

    EXPECT(Dx7Direct3DDevice::GetLiveDeviceCount() == baselineDevs);
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurfs);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

// ---------------------------------------------------------------------------
// S2-15 Bug 1: CDXFXParticleSystem::Render (0x650AF0) Double-Unlock &
// Same-Thread Re-Entrant VB Lock/ProcessVertices vs Cross-Thread Contention
// ---------------------------------------------------------------------------

void TestS215ParticleDoubleUnlockAndCrossThreadVbContention() {
    using namespace bw::dx7;

    const int64_t baselineVb = Dx7VertexBuffer::GetLiveVertexBufferCount();

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    IDirect3D7* d3d = nullptr;
    EXPECT(dd7->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);
    if (!d3d) {
        dd7->Release();
        return;
    }

    D3DMATRIX persp{};
    persp.m[0][0] = 1.0f;
    persp.m[1][1] = 1.0f;
    persp.m[2][2] = 101.0f / 100.0f;
    persp.m[2][3] = 1.0f;
    persp.m[3][2] = -101.0f / 100.0f;

    struct DxfxSrcVert {
        float x, y, z;
    };
    struct DxfxDstVert {
        float sx, sy, sz, rhw;
        DWORD specular;
    };

    D3DVERTEXBUFFERDESC srcDesc{sizeof(D3DVERTEXBUFFERDESC), kD3DVBCAPS_SYSTEMMEMORY, 0x002u, 3u};
    D3DVERTEXBUFFERDESC dstDesc{sizeof(D3DVERTEXBUFFERDESC), kD3DVBCAPS_SYSTEMMEMORY, 0x084u, 3u};
    IDirect3DVertexBuffer7* srcVb = nullptr;
    IDirect3DVertexBuffer7* dstVb = nullptr;
    EXPECT(d3d->CreateVertexBuffer(&srcDesc, &srcVb, 0u) == kD3D_OK && srcVb != nullptr);
    EXPECT(d3d->CreateVertexBuffer(&dstDesc, &dstVb, 0u) == kD3D_OK && dstVb != nullptr);

    if (srcVb && dstVb) {
        Dx7VertexBuffer* dstImpl = Dx7VertexBuffer::FromInterface(dstVb);
        Dx7VertexBuffer* srcImpl = Dx7VertexBuffer::FromInterface(srcVb);

        ProcessVerticesTestDevice dev;
        dev.world.m[3][2] = 10.0f;
        dev.proj = persp;
        dev.viewport = {0u, 0u, 800u, 600u, 0.0f, 1.0f};

        // (a) Exact retail CDXFXParticleSystem::Render (0x650130) two-frame sequence:
        // Frame 1: src Lock(0x21)/Unlock -> dst ProcessVertices -> dst Lock(0x11) -> duplicate src Unlock (dst leaked locked!).
        {
            void* rawSrc = nullptr;
            EXPECT(srcVb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY, &rawSrc, nullptr) == kD3D_OK);
            auto* sv = static_cast<DxfxSrcVert*>(rawSrc);
            sv[0] = {0.0f, 0.0f, 0.0f};   // world (0,0,10) -> sx=400, sy=300, rhw=0.1
            sv[1] = {5.0f, 5.0f, 0.0f};   // world (5,5,10) -> sx=600, sy=150, rhw=0.1
            sv[2] = {-5.0f, -5.0f, 0.0f}; // world (-5,-5,10) -> sx=200, sy=450, rhw=0.1
            EXPECT(srcVb->Unlock() == kD3D_OK);

            const uint64_t srcGenAfterUnlock = srcImpl->GetDirtyGeneration();
            EXPECT(dstVb->ProcessVertices(kD3DVOP_TRANSFORM, 0u, 3u, srcVb, 0u, &dev, 0u) == kD3D_OK);

            void* rawDst = nullptr;
            EXPECT(dstVb->Lock(kDDLOCK_READONLY | kDDLOCK_WAIT, &rawDst, nullptr) == kD3D_OK && rawDst != nullptr);
            const auto* dv = static_cast<const DxfxDstVert*>(rawDst);
            EXPECT(std::fabs(dv[0].sx - 400.0f) < 0.01f && std::fabs(dv[0].sy - 300.0f) < 0.01f);
            EXPECT(std::fabs(dv[1].sx - 600.0f) < 0.01f && std::fabs(dv[1].sy - 150.0f) < 0.01f);
            EXPECT(std::fabs(dv[2].sx - 200.0f) < 0.01f && std::fabs(dv[2].sy - 450.0f) < 0.01f);

            // Retail typo at 0x650AF0: unlocks src a second time instead of unlocking dst!
            EXPECT(srcVb->Unlock() == kD3D_OK);
            EXPECT(srcImpl->GetDirtyGeneration() == srcGenAfterUnlock); // Idempotent: no extra dirtyGen bump.
        }

        // Frame 2: dst is STILL locked READONLY on this thread! Must succeed without 0x8876080E.
        {
            void* rawSrc = nullptr;
            EXPECT(srcVb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY, &rawSrc, nullptr) == kD3D_OK);
            auto* sv = static_cast<DxfxSrcVert*>(rawSrc);
            sv[0] = {5.0f, -5.0f, 0.0f};  // world (5,-5,10) -> sx=600, sy=450, rhw=0.1
            sv[1] = {-5.0f, 5.0f, 0.0f};  // world (-5,5,10) -> sx=200, sy=150, rhw=0.1
            sv[2] = {0.0f, 0.0f, 10.0f};  // world (0,0,20)  -> sx=400, sy=300, rhw=0.05
            EXPECT(srcVb->Unlock() == kD3D_OK);

            const uint64_t dstGenBefore = dstImpl->GetDirtyGeneration();
            EXPECT(dstVb->ProcessVertices(kD3DVOP_TRANSFORM, 0u, 3u, srcVb, 0u, &dev, 0u) == kD3D_OK);
            EXPECT(dstImpl->GetDirtyGeneration() > dstGenBefore);

            void* rawDst2 = nullptr;
            DWORD dstSize = 0u;
            EXPECT(dstVb->Lock(kDDLOCK_READONLY | kDDLOCK_WAIT, &rawDst2, &dstSize) == kD3D_OK);
            EXPECT(rawDst2 != nullptr && dstSize == 3u * sizeof(DxfxDstVert));
            const auto* dv2 = static_cast<const DxfxDstVert*>(rawDst2);
            EXPECT(std::fabs(dv2[0].sx - 600.0f) < 0.01f && std::fabs(dv2[0].sy - 450.0f) < 0.01f);
            EXPECT(std::fabs(dv2[1].sx - 200.0f) < 0.01f && std::fabs(dv2[1].sy - 150.0f) < 0.01f);
            EXPECT(std::fabs(dv2[2].sx - 400.0f) < 0.01f && std::fabs(dv2[2].rhw - 0.05f) < 0.0001f);

            // Second retail duplicate src->Unlock() still returns S_OK.
            EXPECT(srcVb->Unlock() == kD3D_OK);
        }

        // (b) ProcessVerticesLink is still valid under READONLY lock, then same-thread re-entrant
        // writable Lock clears lockReadOnly_ and invalidates ProcessVerticesLink.
        {
            ProcessVerticesLink link{};
            EXPECT(dstImpl->AcquireProcessVerticesLink(link));
            EXPECT(link.srcVb == srcImpl);
            if (link.srcVb) link.srcVb->Release();

            void* writablePtr = nullptr;
            EXPECT(dstVb->Lock(kDDLOCK_WRITEONLY, &writablePtr, nullptr) == kD3D_OK && writablePtr != nullptr);
            ProcessVerticesLink staleLink{};
            EXPECT(!dstImpl->AcquireProcessVerticesLink(staleLink));

            const uint64_t genBeforeUnlock = dstImpl->GetDirtyGeneration();
            EXPECT(dstVb->Unlock() == kD3D_OK);
            EXPECT(dstImpl->GetDirtyGeneration() == genBeforeUnlock + 1u);

            // Same-thread ProcessVertices while src is locked READONLY succeeds cleanly.
            void* srcRo = nullptr;
            EXPECT(srcVb->Lock(kDDLOCK_READONLY, &srcRo, nullptr) == kD3D_OK);
            EXPECT(dstVb->ProcessVertices(kD3DVOP_TRANSFORM, 0u, 3u, srcVb, 0u, &dev, 0u) == kD3D_OK);
            EXPECT(srcVb->Unlock() == kD3D_OK);
        }

        // (c) Cross-thread Lock and ProcessVertices contention must STILL return D3DERR_VERTEXBUFFERLOCKED.
        {
            void* heldDst = nullptr;
            EXPECT(dstVb->Lock(kDDLOCK_READONLY | kDDLOCK_WAIT, &heldDst, nullptr) == kD3D_OK);

            HRESULT otherLockWrite = kD3D_OK;
            HRESULT otherLockRead = kD3D_OK;
            HRESULT otherPvDstLocked = kD3D_OK;
            std::thread worker1([&]() {
                void* p = nullptr;
                otherLockWrite = dstVb->Lock(kDDLOCK_WRITEONLY, &p, nullptr);
                otherLockRead = dstVb->Lock(kDDLOCK_READONLY, &p, nullptr);
                otherPvDstLocked = dstVb->ProcessVertices(kD3DVOP_TRANSFORM, 0u, 3u, srcVb, 0u, &dev, 0u);
            });
            worker1.join();

            EXPECT(otherLockWrite == kD3DERR_VERTEXBUFFERLOCKED);
            EXPECT(otherLockRead == kD3DERR_VERTEXBUFFERLOCKED);
            EXPECT(otherPvDstLocked == kD3DERR_VERTEXBUFFERLOCKED);
            EXPECT(dstVb->Unlock() == kD3D_OK);

            // Cross-thread ProcessVertices with src locked on another thread returns D3DERR_VERTEXBUFFERLOCKED.
            void* heldSrc = nullptr;
            EXPECT(srcVb->Lock(kDDLOCK_WRITEONLY, &heldSrc, nullptr) == kD3D_OK);
            HRESULT otherPvSrcLocked = kD3D_OK;
            std::thread worker2([&]() {
                otherPvSrcLocked = dstVb->ProcessVertices(kD3DVOP_TRANSFORM, 0u, 3u, srcVb, 0u, &dev, 0u);
            });
            worker2.join();
            EXPECT(otherPvSrcLocked == kD3DERR_VERTEXBUFFERLOCKED);

            // Cross-thread Lock(DDLOCK_WAIT) waits until main thread unlocks srcVb, then succeeds.
            std::atomic<bool> workerStarted{false};
            std::atomic<bool> workerAcquired{false};
            HRESULT waitLockHr = E_FAIL;
            std::thread worker3([&]() {
                workerStarted.store(true, std::memory_order_release);
                void* p = nullptr;
                waitLockHr = srcVb->Lock(kDDLOCK_WAIT | kDDLOCK_WRITEONLY, &p, nullptr);
                if (waitLockHr == kD3D_OK) {
                    workerAcquired.store(true, std::memory_order_release);
                    srcVb->Unlock();
                }
            });
            while (!workerStarted.load(std::memory_order_acquire)) {
                Sleep(1);
            }
            Sleep(15);
            EXPECT(!workerAcquired.load(std::memory_order_acquire));
            EXPECT(srcVb->Unlock() == kD3D_OK);
            worker3.join();
            EXPECT(waitLockHr == kD3D_OK && workerAcquired.load(std::memory_order_acquire));
        }
    }

    if (dstVb) dstVb->Release();
    if (srcVb) srcVb->Release();
    d3d->Release();
    dd7->Release();
    EXPECT(Dx7VertexBuffer::GetLiveVertexBufferCount() == baselineVb);
}

// ---------------------------------------------------------------------------
// S2-15 Bug 2: 24-bit RGB888 / BGR888 BMP Staging Surfaces, Generic 16/24/32
// Bitmasks, Mask-Aware SoftwareBlt, Invalid Format Logging & WARP GPU Upload
// ---------------------------------------------------------------------------

void TestS215Rgb24AndGenericBitmaskSurfaces() {
    using namespace bw::dx7;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    // 1. Format metadata & pitch alignment checks for 24-bit RGB888 / BGR888 and generic RGB bitmasks.
    {
        const DDPIXELFORMAT pfRgb24 = MakePixelFormat(PixelFormat::R8G8B8);
        const DDPIXELFORMAT pfBgr24 = MakePixelFormat(PixelFormat::B8G8R8);
        EXPECT(IdentifyPixelFormat(pfRgb24) == PixelFormat::R8G8B8);
        EXPECT(IdentifyPixelFormat(pfBgr24) == PixelFormat::B8G8R8);
        EXPECT(PixelFormatBytesPerPixel(PixelFormat::R8G8B8) == 3u);
        EXPECT(PixelFormatBytesPerPixel(PixelFormat::B8G8R8) == 3u);
        EXPECT(PixelFormatBitCount(PixelFormat::R8G8B8) == 24u);
        EXPECT(PixelFormatBitCount(PixelFormat::B8G8R8) == 24u);
        EXPECT(!HasAlphaChannel(PixelFormat::R8G8B8));
        EXPECT(!HasAlphaChannel(PixelFormat::B8G8R8));
        EXPECT(PixelFormatToDxgi(PixelFormat::R8G8B8) != DXGI_FORMAT_UNKNOWN);
        EXPECT(PixelFormatToDxgi(PixelFormat::B8G8R8) != DXGI_FORMAT_UNKNOWN);
        EXPECT(PixelFormatColorKeyMask(PixelFormat::R8G8B8, pfRgb24) == 0x00FFFFFFu);
        EXPECT(PixelFormatColorKeyMask(PixelFormat::B8G8R8, pfBgr24) == 0x00FFFFFFu);
        EXPECT(ComputeAlignedPitch(3u, PixelFormat::R8G8B8) == 12u); // 3*3=9 -> 4-byte aligned 12
        EXPECT(ComputeAlignedPitch(4u, PixelFormat::R8G8B8) == 12u); // exact 12 bytes, zero padding

        // Generic 16-bit (B5G6R5), 24-bit (G8R8B8), and 32-bit (A8B8G8R8 vs B8G8R8A8).
        DDPIXELFORMAT pfB5G6R5{};
        pfB5G6R5.dwSize = sizeof(DDPIXELFORMAT);
        pfB5G6R5.dwFlags = kDDPF_RGB;
        pfB5G6R5.dwRGBBitCount = 16u;
        pfB5G6R5.dwRBitMask = 0x0000001Fu;
        pfB5G6R5.dwGBitMask = 0x000007E0u;
        pfB5G6R5.dwBBitMask = 0x0000F800u;
        EXPECT(IdentifyPixelFormat(pfB5G6R5) == PixelFormat::GenericRgb16);
        EXPECT(!HasAlphaChannel(PixelFormat::GenericRgb16, pfB5G6R5));

        DDPIXELFORMAT pfAbgr32{};
        pfAbgr32.dwSize = sizeof(DDPIXELFORMAT);
        pfAbgr32.dwFlags = kDDPF_RGB | kDDPF_ALPHAPIXELS;
        pfAbgr32.dwRGBBitCount = 32u;
        pfAbgr32.dwRBitMask = 0x000000FFu;
        pfAbgr32.dwGBitMask = 0x0000FF00u;
        pfAbgr32.dwBBitMask = 0x00FF0000u;
        pfAbgr32.dwRGBAlphaBitMask = 0xFF000000u;
        EXPECT(IdentifyPixelFormat(pfAbgr32) == PixelFormat::GenericRgb32);
        EXPECT(HasAlphaChannel(PixelFormat::GenericRgb32, pfAbgr32));

        DDPIXELFORMAT pfBgra32{};
        pfBgra32.dwSize = sizeof(DDPIXELFORMAT);
        pfBgra32.dwFlags = kDDPF_RGB | kDDPF_ALPHAPIXELS;
        pfBgra32.dwRGBBitCount = 32u;
        pfBgra32.dwRBitMask = 0x0000FF00u;
        pfBgra32.dwGBitMask = 0x00FF0000u;
        pfBgra32.dwBBitMask = 0xFF000000u;
        pfBgra32.dwRGBAlphaBitMask = 0x000000FFu;
        EXPECT(IdentifyPixelFormat(pfBgra32) == PixelFormat::GenericRgb32);

        // CRITICAL: SoftwareBlt between two GenericRgb32 buffers with DIFFERENT channel masks
        // must NOT take the raw memcpy fast path!
        uint32_t srcPx = 0x80332211u; // ABGR32: R=0x11, G=0x22, B=0x33, A=0x80
        uint32_t dstPx = 0u;
        ConstSurfaceBufferView srcView{&srcPx, 1u, 1u, 4u, PixelFormat::GenericRgb32, pfAbgr32};
        SurfaceBufferView dstView{&dstPx, 1u, 1u, 4u, PixelFormat::GenericRgb32, pfBgra32};
        SoftwareBltParams blt{};
        blt.dstRect = {0, 0, 1, 1};
        blt.srcRect = {0, 0, 1, 1};
        EXPECT(SoftwareBlt(dstView, srcView, blt));
        // BGRA32 expected: B=0x33<<24, G=0x22<<16, R=0x11<<8, A=0x80 -> 0x33221180.
        EXPECT(dstPx == 0x33221180u);

        // Invalid pixel formats (overlapping masks, non-contiguous masks, zero masks) must fail.
        DDPIXELFORMAT badOverlap = pfRgb24;
        badOverlap.dwGBitMask = 0x0001FF00u;
        EXPECT(IdentifyPixelFormat(badOverlap) == PixelFormat::Unknown);

        DDPIXELFORMAT badDisjoint = pfRgb24;
        badDisjoint.dwRBitMask = 0x00A00000u;
        EXPECT(IdentifyPixelFormat(badDisjoint) == PixelFormat::Unknown);

        DDPIXELFORMAT badZero{};
        badZero.dwSize = sizeof(DDPIXELFORMAT);
        badZero.dwFlags = kDDPF_RGB;
        badZero.dwRGBBitCount = 24u;
        EXPECT(IdentifyPixelFormat(badZero) == PixelFormat::Unknown);
    }

    IDirectDraw7* dd7 = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd7) return;

    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.debugLayer = false;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);

    // 2. Odd-width (3x3) 24-bit R8G8B8 and B8G8R8 SYSTEMMEMORY staging surfaces + Lock/Unlock
    // writing exact raw bytes + Blt into 16-bit and 32-bit GPU textures (non-black crates/vehicles).
    const Rgba8 kGrid3x3[9] = {
        {255,   0,   0, 255}, // (0,0) red
        {  0, 255,   0, 255}, // (1,0) green
        {  0,   0, 255, 255}, // (2,0) blue
        {255, 255,   0, 255}, // (0,1) yellow
        {  0, 255, 255, 255}, // (1,1) cyan
        {255,   0, 255, 255}, // (2,1) magenta
        {184, 124,  56, 255}, // (0,2) crate wood brown
        { 88, 112,  48, 255}, // (1,2) military olive
        {255, 255, 255, 255}, // (2,2) white
    };

    auto createSurf = [&](DWORD w, DWORD h, DWORD caps, const DDPIXELFORMAT& pf) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 desc{};
        desc.dwSize = sizeof(desc);
        desc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        desc.dwWidth = w;
        desc.dwHeight = h;
        desc.ddsCaps.dwCaps = caps;
        desc.ddpfPixelFormat = pf;
        IDirectDrawSurface7* s = nullptr;
        const HRESULT hr = dd7->CreateSurface(&desc, &s, nullptr);
        EXPECT(hr == kDD_OK && s != nullptr);
        return s;
    };

    IDirectDrawSurface7* stageRgb24 = createSurf(
        3u, 3u, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_SYSTEMMEMORY, MakePixelFormat(PixelFormat::R8G8B8));
    IDirectDrawSurface7* stageBgr24 = createSurf(
        3u, 3u, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_SYSTEMMEMORY, MakePixelFormat(PixelFormat::B8G8R8));

    if (stageRgb24 && stageBgr24) {
        // Populate R8G8B8 with exact little-endian B,G,R bytes (Windows 24-bit BMP layout).
        {
            DDSURFACEDESC2 ld{};
            ld.dwSize = sizeof(ld);
            EXPECT(stageRgb24->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
            EXPECT(ld.lPitch == 12); // 3 * 3 = 9 aligned up to 12 bytes
            auto* base = static_cast<uint8_t*>(ld.lpSurface);
            for (uint32_t y = 0; y < 3u; ++y) {
                uint8_t* row = base + static_cast<size_t>(y) * static_cast<size_t>(ld.lPitch);
                for (uint32_t x = 0; x < 3u; ++x) {
                    const Rgba8& c = kGrid3x3[y * 3u + x];
                    row[x * 3u + 0u] = c.b;
                    row[x * 3u + 1u] = c.g;
                    row[x * 3u + 2u] = c.r;
                }
            }
            EXPECT(stageRgb24->Unlock(nullptr) == kDD_OK);
        }

        // Populate B8G8R8 with exact little-endian R,G,B bytes.
        {
            DDSURFACEDESC2 ld{};
            ld.dwSize = sizeof(ld);
            EXPECT(stageBgr24->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
            EXPECT(ld.lPitch == 12);
            auto* base = static_cast<uint8_t*>(ld.lpSurface);
            for (uint32_t y = 0; y < 3u; ++y) {
                uint8_t* row = base + static_cast<size_t>(y) * static_cast<size_t>(ld.lPitch);
                for (uint32_t x = 0; x < 3u; ++x) {
                    const Rgba8& c = kGrid3x3[y * 3u + x];
                    row[x * 3u + 0u] = c.r;
                    row[x * 3u + 1u] = c.g;
                    row[x * 3u + 2u] = c.b;
                }
            }
            EXPECT(stageBgr24->Unlock(nullptr) == kDD_OK);
        }

        // Verify direct CopyPixelsAsRgba8 on both 24-bit staging surfaces.
        for (IDirectDrawSurface7* srcSurf : {stageRgb24, stageBgr24}) {
            std::vector<uint8_t> rgba;
            uint32_t rw = 0, rh = 0;
            uint64_t gen = 0;
            EXPECT(Dx7Surface::FromInterface(srcSurf)->CopyPixelsAsRgba8(rgba, rw, rh, gen));
            EXPECT(rw == 3u && rh == 3u);
            for (uint32_t i = 0; i < 9u; ++i) {
                EXPECT(rgba[i * 4u + 0u] == kGrid3x3[i].r);
                EXPECT(rgba[i * 4u + 1u] == kGrid3x3[i].g);
                EXPECT(rgba[i * 4u + 2u] == kGrid3x3[i].b);
                EXPECT(rgba[i * 4u + 3u] == 255u);
            }
        }

        // Blt 24-bit R8G8B8 staging surface into 16-bit and 32-bit textures and verify RGB channels.
        const PixelFormat targetFormats[] = {
            PixelFormat::R5G6B5,
            PixelFormat::A1R5G5B5,
            PixelFormat::X8R8G8B8,
            PixelFormat::A8R8G8B8,
        };
        for (PixelFormat dstFmt : targetFormats) {
            IDirectDrawSurface7* tex = createSurf(3u, 3u, kDDSCAPS_TEXTURE, MakePixelFormat(dstFmt));
            if (!tex) continue;

            EXPECT(tex->Blt(nullptr, stageRgb24, nullptr, kDDBLT_WAIT, nullptr) == kDD_OK);

            std::vector<uint8_t> rgba;
            uint32_t rw = 0, rh = 0;
            uint64_t gen = 0;
            EXPECT(Dx7Surface::FromInterface(tex)->CopyPixelsAsRgba8(rgba, rw, rh, gen));
            EXPECT(rw == 3u && rh == 3u);

            const int tol = (dstFmt == PixelFormat::X8R8G8B8 || dstFmt == PixelFormat::A8R8G8B8) ? 0 : 8;
            for (uint32_t i = 0; i < 9u; ++i) {
                const uint8_t* px = &rgba[i * 4u];
                EXPECT(std::abs(static_cast<int>(px[0]) - static_cast<int>(kGrid3x3[i].r)) <= tol);
                EXPECT(std::abs(static_cast<int>(px[1]) - static_cast<int>(kGrid3x3[i].g)) <= tol);
                EXPECT(std::abs(static_cast<int>(px[2]) - static_cast<int>(kGrid3x3[i].b)) <= tol);
                EXPECT(px[3] == 255u);
            }
            tex->Release();
        }

        // 3. ColorKey Blt on 24-bit R8G8B8 (magenta 0x00FF00FF at (2,1) skipped during Blt).
        {
            DDCOLORKEY magKey{0x00FF00FFu, 0x00FF00FFu};
            EXPECT(stageRgb24->SetColorKey(kDDCKEY_SRCBLT, &magKey) == kDD_OK);

            IDirectDrawSurface7* dstCk = createSurf(3u, 3u, kDDSCAPS_TEXTURE, MakePixelFormat(PixelFormat::X8R8G8B8));
            if (dstCk) {
                DDBLTFX fillFx{};
                fillFx.dwSize = sizeof(fillFx);
                fillFx.dwFillColor = 0x00112233u; // distinct sentinel background
                EXPECT(dstCk->Blt(nullptr, nullptr, nullptr, kDDBLT_COLORFILL | kDDBLT_WAIT, &fillFx) == kDD_OK);
                EXPECT(dstCk->Blt(nullptr, stageRgb24, nullptr, kDDBLT_WAIT | kDDBLT_KEYSRC, nullptr) == kDD_OK);

                std::vector<uint8_t> rgba;
                uint32_t rw = 0, rh = 0;
                uint64_t gen = 0;
                EXPECT(Dx7Surface::FromInterface(dstCk)->CopyPixelsAsRgba8(rgba, rw, rh, gen));
                // (2,1) index 5 was magenta -> must retain sentinel (R=0x11, G=0x22, B=0x33).
                EXPECT(rgba[5u * 4u + 0u] == 0x11u && rgba[5u * 4u + 1u] == 0x22u && rgba[5u * 4u + 2u] == 0x33u);
                // (0,2) index 6 crate brown must have been blitted.
                EXPECT(rgba[6u * 4u + 0u] == 184u && rgba[6u * 4u + 1u] == 124u && rgba[6u * 4u + 2u] == 56u);
                dstCk->Release();
            }

            // CopyPixelsAsRgba8 on stageRgb24 itself turns magenta (index 5) alpha -> 0.
            std::vector<uint8_t> ckRgba;
            uint32_t rw = 0, rh = 0;
            uint64_t gen = 0;
            EXPECT(Dx7Surface::FromInterface(stageRgb24)->CopyPixelsAsRgba8(ckRgba, rw, rh, gen));
            EXPECT(ckRgba[5u * 4u + 3u] == 0u);
            EXPECT(ckRgba[6u * 4u + 3u] == 255u);
        }
    }

    if (stageRgb24) stageRgb24->Release();
    if (stageBgr24) stageBgr24->Release();

    // 4. Exact-buffer-end 4x2 (pitch=12, zero padding) 24-bit R8G8B8 + WARP GPU SRV upload & readback.
    {
        IDirectDrawSurface7* tex24 = createSurf(
            4u, 2u, kDDSCAPS_TEXTURE, MakePixelFormat(PixelFormat::R8G8B8));
        if (tex24) {
            DDBLTFX fillFx{};
            fillFx.dwSize = sizeof(fillFx);
            fillFx.dwFillColor = 0x00DC8C28u; // R=220, G=140, B=40
            EXPECT(tex24->Blt(nullptr, nullptr, nullptr, kDDBLT_COLORFILL | kDDBLT_WAIT, &fillFx) == kDD_OK);

            // Overwrite last pixel (3,1) at exact end of 24-byte buffer (bytes 21, 22, 23).
            DDSURFACEDESC2 ld{};
            ld.dwSize = sizeof(ld);
            EXPECT(tex24->Lock(nullptr, &ld, kDDLOCK_WAIT | kDDLOCK_WRITEONLY, nullptr) == kDD_OK);
            EXPECT(ld.lPitch == 12);
            auto* lastRow = static_cast<uint8_t*>(ld.lpSurface) + ld.lPitch;
            lastRow[9] = 0x99u;  // B
            lastRow[10] = 0x66u; // G
            lastRow[11] = 0x33u; // R
            EXPECT(tex24->Unlock(nullptr) == kDD_OK);

            D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
            EXPECT(backend != nullptr && backend->IsInitialized());
            if (backend) {
                Dx7Surface* impl24 = Dx7Surface::FromInterface(tex24);
                ID3D11ShaderResourceView* srv = backend->SyncSurfaceTexture(impl24);
                EXPECT(srv != nullptr);

                std::vector<uint8_t> rb;
                uint32_t rw = 0, rh = 0;
                EXPECT(backend->ReadbackTexture2D(impl24->GetGpuTexture(), 0u, rb, rw, rh));
                EXPECT(rw == 4u && rh == 2u);
                EXPECT(PixelNear(&rb[0], 220, 140, 40, 255));
                EXPECT(PixelNear(&rb[(1u * rw + 3u) * 4u], 0x33, 0x66, 0x99, 255));
            }
            tex24->Release();
        }
    }

    // 5. Diagnostic warning logged when CreateSurface returns DDERR_INVALIDPIXELFORMAT (no em dashes).
    {
        const auto tmpDir = MakeUniqueTempDir(L"s215_invalid_pf");
        const auto logPath = tmpDir / L"invalid_pf.log";
        bw::Logger::Init(logPath.wstring());

        DDSURFACEDESC2 badDesc{};
        badDesc.dwSize = sizeof(badDesc);
        badDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        badDesc.dwWidth = 8u;
        badDesc.dwHeight = 8u;
        badDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_SYSTEMMEMORY;
        badDesc.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
        badDesc.ddpfPixelFormat.dwFlags = kDDPF_FOURCC;
        badDesc.ddpfPixelFormat.dwFourCC = 0x31545844u; // "DXT1"

        IDirectDrawSurface7* badSurf = nullptr;
        EXPECT(dd7->CreateSurface(&badDesc, &badSurf, nullptr) == kDDERR_INVALIDPIXELFORMAT);
        EXPECT(badSurf == nullptr);

        bw::Logger::Shutdown();
        const std::string logText = ReadTextFile(logPath);
        std::error_code ec;
        std::filesystem::remove_all(tmpDir, ec);

        EXPECT(logText.find("DDERR_INVALIDPIXELFORMAT") != std::string::npos);
        EXPECT(logText.find("ddpf.dwSize=32") != std::string::npos);
        EXPECT(logText.find("dwFourCC=0x31545844") != std::string::npos);
        EXPECT(logText.find("dwCaps=0x00000840") != std::string::npos);
        EXPECT(!ContainsEmDash(logText));
    }

    dd7->Release();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

void TestStage4AdaptiveFogMaxFpsAndBridge() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    // 1. Pure ComputeAdaptiveFogDensity math tests.
    {
        const float base = 0.005f;
        EXPECT(std::fabs(ComputeAdaptiveFogDensity(base, 150.0f, false) - base) < 1e-7f);
        EXPECT(std::fabs(ComputeAdaptiveFogDensity(base, 0.0f, true) - base) < 1e-7f);
        EXPECT(std::fabs(ComputeAdaptiveFogDensity(base, 45.0f, true) - base) < 1e-7f);
        EXPECT(std::fabs(ComputeAdaptiveFogDensity(base, 95.0f, true) - base * 0.80f) < 1e-6f);
        EXPECT(std::fabs(ComputeAdaptiveFogDensity(base, 145.0f, true) - base * 0.60f) < 1e-6f);
        EXPECT(std::fabs(ComputeAdaptiveFogDensity(base, 250.0f, true) - base * 0.60f) < 1e-6f);
        EXPECT(std::fabs(ComputeAdaptiveFogDensity(0.0f, 120.0f, true) - 0.0f) < 1e-7f);
        EXPECT(std::fabs(ComputeAdaptiveFogDensity(-0.01f, 120.0f, true) - (-0.01f)) < 1e-7f);

        const float nanVal = std::numeric_limits<float>::quiet_NaN();
        EXPECT(std::isnan(ComputeAdaptiveFogDensity(nanVal, 120.0f, true)));
        EXPECT(std::fabs(ComputeAdaptiveFogDensity(base, nanVal, true) - base) < 1e-7f);

        // Strictly monotonically decreasing on [45, 145].
        float prev = ComputeAdaptiveFogDensity(base, 45.0f, true);
        for (float z = 55.0f; z <= 145.0f; z += 10.0f) {
            const float cur = ComputeAdaptiveFogDensity(base, z, true);
            EXPECT(cur < prev);
            prev = cur;
        }
    }

    // 2. Pure QPC MaxFPS FramePacerStep math tests.
    {
        const int64_t freq = 10'000'000; // 10 MHz QPC

        // MaxFps = 0 -> complete no-op.
        const FramePacerStep off = ComputeFramePacerStep(1'000'000, 900'000, freq, 0);
        EXPECT(!off.shouldWait && off.nextTargetTick == 0 && off.sleepMs == 0u && off.remainingTicks == 0);

        // Invalid frequency -> no-op.
        const FramePacerStep badFreq = ComputeFramePacerStep(1'000'000, 900'000, 0, 60);
        EXPECT(!badFreq.shouldWait && badFreq.nextTargetTick == 0);

        // First paced frame anchors without waiting.
        const FramePacerStep first = ComputeFramePacerStep(5'000'000, 0, freq, 60);
        EXPECT(!first.shouldWait && first.nextTargetTick == 5'000'000 && first.sleepMs == 0u);

        // Fast 60 FPS frame (2 ms elapsed out of 16.667 ms): coarse Sleep = 12 ms with 2 ms spin margin.
        const int64_t frameTicks60 = (freq + 30) / 60; // 166,667 ticks
        const FramePacerStep fast = ComputeFramePacerStep(5'000'000 + 20'000, 5'000'000, freq, 60, 2);
        EXPECT(fast.shouldWait);
        EXPECT(fast.nextTargetTick == 5'000'000 + frameTicks60);
        EXPECT(fast.remainingTicks == frameTicks60 - 20'000);
        EXPECT(fast.sleepMs == 12u);

        // Within coarse margin (1.5 ms left): wait via yield/spin only (sleepMs == 0).
        const FramePacerStep nearEnd = ComputeFramePacerStep(
            5'000'000 + frameTicks60 - 15'000, 5'000'000, freq, 60, 2);
        EXPECT(nearEnd.shouldWait);
        EXPECT(nearEnd.sleepMs == 0u);
        EXPECT(nearEnd.remainingTicks == 15'000);

        // Slightly behind (0.5 frame late): no wait, keeps steady cadence.
        const FramePacerStep slightLate = ComputeFramePacerStep(
            5'000'000 + frameTicks60 + 50'000, 5'000'000, freq, 60, 2);
        EXPECT(!slightLate.shouldWait);
        EXPECT(slightLate.nextTargetTick == 5'000'000 + frameTicks60);

        // Hitch / stall (> 1 frame late): drift clamps to nowTick to prevent burst catch-up.
        const int64_t stalledNow = 5'000'000 + frameTicks60 * 5;
        const FramePacerStep stalled = ComputeFramePacerStep(stalledNow, 5'000'000, freq, 60, 2);
        EXPECT(!stalled.shouldWait);
        EXPECT(stalled.nextTargetTick == stalledNow);

        // High cap clamps cleanly to 500 FPS (2 ms = 20,000 ticks at 10 MHz).
        const FramePacerStep clamped500 = ComputeFramePacerStep(1'000'000 + 5'000, 1'000'000, freq, 9999, 1);
        EXPECT(clamped500.shouldWait);
        EXPECT(clamped500.nextTargetTick == 1'000'000 + 20'000);
    }

    // 3. Stage 4 Bridge state: lights, loot markers, validation, caps, and frame reset.
    {
        ResetBridgeState();
        EXPECT(!GetBridgeFrameMarkers().worldGeometryEndMarked);
        EXPECT(!GetBridgeFrameMarkers().worldEndMarked);
        EXPECT(CopyBridgeSubmittedLights().empty());
        EXPECT(CopyBridgeSubmittedLootMarkers().empty());

        MarkBridgeWorldGeometryEnd();
        MarkBridgeWorldEnd();
        const BridgeFrameMarkers m1 = GetBridgeFrameMarkers();
        EXPECT(m1.worldGeometryEndMarked && m1.worldEndMarked);
        EXPECT(m1.worldGeometryEndCount == 1u && m1.worldEndCount == 1u);

        // Point + spot lights; invalid lights rejected; spot direction normalized.
        BwDx7DynamicLight pt{};
        pt.type = kDynamicLightTypePoint;
        pt.sourceId = 1u;
        pt.pos[0] = 10.0f; pt.pos[1] = 20.0f; pt.pos[2] = 5.0f;
        pt.radius = 15.0f;
        pt.color[0] = 1.0f; pt.color[1] = 0.8f; pt.color[2] = 0.4f;
        pt.intensity = 1.2f;
        SubmitBridgeLight(&pt);

        BwDx7DynamicLight spot{};
        spot.type = kDynamicLightTypeSpot;
        spot.sourceId = 2u;
        spot.pos[0] = 1.0f; spot.pos[1] = 2.0f; spot.pos[2] = 3.0f;
        spot.radius = 25.0f;
        spot.dir[0] = 0.0f; spot.dir[1] = 3.0f; spot.dir[2] = 4.0f; // len = 5 -> (0, 0.6, 0.8)
        spot.coneCos = 2.0f; // clamped to 1.0
        spot.color[0] = 1.0f; spot.color[1] = 1.0f; spot.color[2] = 0.9f;
        spot.intensity = 0.9f;
        SubmitBridgeLight(&spot);

        BwDx7DynamicLight badLight = pt;
        badLight.radius = 0.0f;
        SubmitBridgeLight(&badLight);
        badLight = pt;
        badLight.type = 99u;
        SubmitBridgeLight(&badLight);
        SubmitBridgeLight(nullptr);

        const auto lights = CopyBridgeSubmittedLights();
        EXPECT(lights.size() == 2u);
        if (lights.size() == 2u) {
            EXPECT(lights[0].type == kDynamicLightTypePoint && lights[0].sourceId == 1u);
            EXPECT(lights[1].type == kDynamicLightTypeSpot);
            EXPECT(std::fabs(lights[1].dir[1] - 0.6f) < 1e-5f);
            EXPECT(std::fabs(lights[1].dir[2] - 0.8f) < 1e-5f);
            EXPECT(std::fabs(lights[1].coneCos - 1.0f) < 1e-5f);
        }

        // Loot markers replace list, filter bad kind/NaN, and clear on count==0.
        BwDx7LootMarker rawMarkers[4] = {
            {{1.0f, 2.0f, 3.0f}, kLootMarkerKindItem},
            {{4.0f, 5.0f, 6.0f}, kLootMarkerKindCrate},
            {{7.0f, 8.0f, 9.0f}, 99u}, // invalid kind -> filtered
            {{std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f}, kLootMarkerKindItem}, // NaN -> filtered
        };
        SubmitBridgeLootMarkers(rawMarkers, 4u);
        const auto markers = CopyBridgeSubmittedLootMarkers();
        EXPECT(markers.size() == 2u);
        if (markers.size() == 2u) {
            EXPECT(markers[0].kind == kLootMarkerKindItem);
            EXPECT(markers[1].kind == kLootMarkerKindCrate);
        }

        // Stage 5 ABI v3: simTimeSec & grass bender submit/copy/filter/cap/frame-reset behavior.
        EXPECT(GetBridgeSimTime() == 0.0f);
        EXPECT(CopyBridgeSubmittedGrassBenders().empty());

        SetBridgeSimTime(17.5f);
        EXPECT(std::fabs(GetBridgeSimTime() - 17.5f) < 1e-5f);
        // NaN / Inf ignored (preserves stored simTimeSec); negative clamped to 0.0f.
        SetBridgeSimTime(std::numeric_limits<float>::quiet_NaN());
        SetBridgeSimTime(std::numeric_limits<float>::infinity());
        EXPECT(std::fabs(GetBridgeSimTime() - 17.5f) < 1e-5f);
        SetBridgeSimTime(-5.0f);
        EXPECT(GetBridgeSimTime() == 0.0f);
        SetBridgeSimTime(33.25f);

        BwDx7GrassBender rawBenders[6] = {
            {{10.0f, 20.0f, 1.0f}, 0.70f, 0.75f, 0u},
            {{30.0f, 40.0f, 2.0f}, 2.50f, 1.00f, 0xFFFFu}, // extra bits masked to kGrassBenderFlagVehicle
            {{std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f}, 1.0f, 1.0f, 0u}, // NaN pos -> filtered
            {{1.0f, 2.0f, 3.0f}, 0.0f, 1.0f, 0u}, // radius <= 0 -> filtered
            {{1.0f, 2.0f, 3.0f}, 1.0f, 0.0f, 0u}, // strength <= 0 -> filtered
            {{1.0f, 2.0f, 3.0f}, std::numeric_limits<float>::infinity(), 1.0f, 0u}, // Inf radius -> filtered
        };
        SubmitBridgeGrassBenders(rawBenders, 6u);
        const auto benders = CopyBridgeSubmittedGrassBenders();
        EXPECT(benders.size() == 2u);
        if (benders.size() == 2u) {
            EXPECT(benders[0].flags == 0u);
            EXPECT(std::fabs(benders[0].radius - 0.70f) < 1e-5f);
            EXPECT(benders[1].flags == kGrassBenderFlagVehicle);
            EXPECT(std::fabs(benders[1].radius - 2.50f) < 1e-5f);
        }

        // Cap at kMaxSubmittedGrassBenders (256).
        std::vector<BwDx7GrassBender> manyBenders(300u, rawBenders[0]);
        SubmitBridgeGrassBenders(manyBenders.data(), static_cast<uint32_t>(manyBenders.size()));
        EXPECT(CopyBridgeSubmittedGrassBenders().size() == kMaxSubmittedGrassBenders);

        // BeginBridgeFrame clears per-frame lights, loot markers, grass benders, and marked flags,
        // while preserving monotonic counts and simTimeSec.
        BeginBridgeFrame();
        EXPECT(CopyBridgeSubmittedLights().empty());
        EXPECT(CopyBridgeSubmittedLootMarkers().empty());
        EXPECT(CopyBridgeSubmittedGrassBenders().empty());
        EXPECT(std::fabs(GetBridgeSimTime() - 33.25f) < 1e-5f);
        const BridgeFrameMarkers m2 = GetBridgeFrameMarkers();
        EXPECT(!m2.worldGeometryEndMarked && !m2.worldEndMarked);
        EXPECT(m2.worldGeometryEndCount == 1u && m2.worldEndCount == 1u);

        // ResetBridgeState clears BOTH grass benders AND simTimeSec.
        SubmitBridgeGrassBenders(rawBenders, 2u);
        EXPECT(CopyBridgeSubmittedGrassBenders().size() == 2u);
        ResetBridgeState();
        EXPECT(GetBridgeSimTime() == 0.0f);
        EXPECT(CopyBridgeSubmittedGrassBenders().empty());
    }

    // 4. Headless WARP end-to-end verification of Adaptive Fog (both Recorded Shadows=1 and Immediate Shadows=0)
    //    plus non-mutation of FFP FOGDENSITY and WorldGeometryEnd/WorldEnd command index tracking.
    {
        const int64_t baselineSurf = Dx7Surface::GetLiveSurfaceCount();
        const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();
        ResetBridgeState();

        IDirectDraw7* dd = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
        if (!dd) return;
        Dx7DirectDraw* ddImpl = static_cast<Dx7DirectDraw*>(dd);
        D3D11BackendOptions opts{};
        opts.forceWarp = true;
        opts.overrideVSync = true;
        opts.vsyncValue = false;
        ddImpl->ConfigureD3D11Backend(opts);
        D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
        EXPECT(backend != nullptr && backend->IsInitialized());

        DDSURFACEDESC2 rtDesc{};
        rtDesc.dwSize = sizeof(rtDesc);
        rtDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        rtDesc.dwWidth = 64u;
        rtDesc.dwHeight = 64u;
        rtDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE;
        rtDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::X8R8G8B8);
        IDirectDrawSurface7* rtSurfIface = nullptr;
        EXPECT(dd->CreateSurface(&rtDesc, &rtSurfIface, nullptr) == kDD_OK);

        DDSURFACEDESC2 zDesc{};
        zDesc.dwSize = sizeof(zDesc);
        zDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        zDesc.dwWidth = 64u;
        zDesc.dwHeight = 64u;
        zDesc.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER;
        zDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::Z24X8);
        IDirectDrawSurface7* zSurfIface = nullptr;
        EXPECT(dd->CreateSurface(&zDesc, &zSurfIface, nullptr) == kDD_OK);
        EXPECT(rtSurfIface->AddAttachedSurface(zSurfIface) == kDD_OK);

        IDirect3D7* d3d = nullptr;
        EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);
        IDirect3DDevice7* devIface = nullptr;
        EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, rtSurfIface, &devIface) == kD3D_OK);
        Dx7Direct3DDevice* dev = Dx7Direct3DDevice::FromInterface(devIface);
        Dx7Surface* rtSurf = Dx7Surface::FromInterface(rtSurfIface);

        if (dev && rtSurf && backend) {
            struct PosDiffVert {
                float x, y, z;
                DWORD diffuse;
            };
            // Large black quad at world z = 0, camera at (0, 0, 150) looking toward -Z (distance = 150).
            const PosDiffVert quad[6] = {
                {-200.0f, -200.0f, 0.0f, 0xFF000000u},
                {-200.0f,  200.0f, 0.0f, 0xFF000000u},
                { 200.0f,  200.0f, 0.0f, 0xFF000000u},
                {-200.0f, -200.0f, 0.0f, 0xFF000000u},
                { 200.0f,  200.0f, 0.0f, 0xFF000000u},
                { 200.0f, -200.0f, 0.0f, 0xFF000000u},
            };

            // View matrix with camera at (0, 0, 150) -> invView.m[3][2] == 150.0f.
            D3DMATRIX identity = MakeIdentityD3DMatrix();
            D3DMATRIX view = MakeIdentityD3DMatrix();
            view.m[3][2] = -150.0f;

            // Orthographic projection mapping x,y in [-100,100] and z in [-200,0] into clip space.
            D3DMATRIX proj = MakeIdentityD3DMatrix();
            proj.m[0][0] = 1.0f / 100.0f;
            proj.m[1][1] = 1.0f / 100.0f;
            proj.m[2][2] = -1.0f / 200.0f;
            proj.m[3][2] = 0.0f;

            const DWORD rawFogDensityBits = FloatToDwordBits(0.005f);

            auto renderCenterChannel = [&](bool shadowsOn, bool adaptiveFogOn, SceneMode mode, bool emitBoundaries) -> uint8_t {
                ShadowsConfig sc{};
                sc.enabled = shadowsOn;
                backend->SetShadowsConfigOverride(true, sc);

                GraphicsConfig gc{};
                gc.adaptiveFog = adaptiveFogOn;
                gc.dynamicLights = false;
                gc.ssao = false;
                gc.fxaa = false;
                backend->SetGraphicsConfigOverride(true, gc);

                SetBridgeSceneMode(static_cast<uint32_t>(mode));
                devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &identity);
                devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &view);
                devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj);
                devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
                devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
                devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE);
                devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, TRUE);
                devIface->SetRenderState(kD3DRENDERSTATE_FOGVERTEXMODE, kD3DFOG_EXP2);
                devIface->SetRenderState(kD3DRENDERSTATE_FOGTABLEMODE, kD3DFOG_NONE);
                devIface->SetRenderState(kD3DRENDERSTATE_FOGCOLOR, 0xFFFFFFFFu);
                devIface->SetRenderState(kD3DRENDERSTATE_FOGDENSITY, rawFogDensityBits);

                EXPECT(devIface->BeginScene() == kD3D_OK);
                EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kD3DFVF_XYZ | kD3DFVF_DIFFUSE,
                                               const_cast<PosDiffVert*>(quad), 6u, 0u) == kD3D_OK);
                if (emitBoundaries) {
                    MarkBridgeWorldGeometryEnd();
                    EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kD3DFVF_XYZ | kD3DFVF_DIFFUSE,
                                                   const_cast<PosDiffVert*>(quad), 6u, 0u) == kD3D_OK);
                    MarkBridgeWorldEnd();
                }
                EXPECT(devIface->EndScene() == kD3D_OK);

                // FFP FOGDENSITY must NEVER be mutated by adaptive fog!
                DWORD storedBits = 0u;
                EXPECT(devIface->GetRenderState(kD3DRENDERSTATE_FOGDENSITY, &storedBits) == kD3D_OK);
                EXPECT(storedBits == rawFogDensityBits);

                EXPECT(backend->ReadbackSurfaceMip0ToCpu(rtSurf));
                DDSURFACEDESC2 lockDesc{};
                lockDesc.dwSize = sizeof(lockDesc);
                uint8_t pixelR = 0u;
                if (rtSurfIface->Lock(nullptr, &lockDesc, kDDLOCK_WAIT | kDDLOCK_READONLY, nullptr) == kDD_OK) {
                    const auto* row = static_cast<const uint8_t*>(lockDesc.lpSurface) + 32u * lockDesc.lPitch;
                    pixelR = row[32u * 4u + 2u]; // X8R8G8B8 -> R at +2
                    rtSurfIface->Unlock(nullptr);
                }
                return pixelR;
            };

            // Recorded path (Shadows=1) in Mission: AdaptiveFog=1 eases distant haze vs AdaptiveFog=0.
            // Command stream: Clear(0), Draw1(1), WorldGeometryEnd(2), Draw2(3) -> WorldEnd at index 4.
            const uint8_t missionRecOff = renderCenterChannel(true, false, SceneMode::Mission, true);
            EXPECT(dev->GetLastFlushedWorldGeometryEndCmdIndex() == 2u);
            EXPECT(dev->GetLastFlushedWorldEndCmdIndex() == 4u);
            const uint8_t missionRecOn = renderCenterChannel(true, true, SceneMode::Mission, false);
            EXPECT(missionRecOff >= 95u && missionRecOff <= 125u);
            EXPECT(missionRecOn >= 35u && missionRecOn <= 60u);
            EXPECT(missionRecOn + 40u < missionRecOff);

            // Immediate path (Shadows=0) in Mission: identical adaptive fog easing!
            const uint8_t missionImmOff = renderCenterChannel(false, false, SceneMode::Mission, false);
            const uint8_t missionImmOn = renderCenterChannel(false, true, SceneMode::Mission, false);
            EXPECT(missionImmOff >= 95u && missionImmOff <= 125u);
            EXPECT(missionImmOn >= 35u && missionImmOn <= 60u);
            EXPECT(missionImmOn + 40u < missionImmOff);

            // Non-Mission (Bunker) must NOT apply Mission adaptive fog easing.
            const uint8_t bunkerOn = renderCenterChannel(false, true, SceneMode::Bunker, false);
            EXPECT(bunkerOn >= 95u && bunkerOn <= 125u);

            backend->SetShadowsConfigOverride(false, ShadowsConfig{});
            backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
        }

        if (devIface) devIface->Release();
        if (d3d) d3d->Release();
        if (zSurfIface) zSurfIface->Release();
        if (rtSurfIface) rtSurfIface->Release();
        dd->Release();
        ResetBridgeState();
        EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
        EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
    }
}

void TestStage4WorldRecorderAndDynamicLightsWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    // 1. Pure SelectAndPopulateDynamicLights: deduplication by sourceId, top-32 cap & distance priority.
    {
        std::vector<BwDx7DynamicLight> lights;
        // Two duplicate sourceId=101 lights -> must merge into 1 keeping stronger intensity & max radius.
        BwDx7DynamicLight dupA{};
        dupA.type = kDynamicLightTypePoint;
        dupA.sourceId = 101u;
        dupA.pos[0] = 0.0f; dupA.pos[1] = 0.0f; dupA.pos[2] = 2.0f;
        dupA.radius = 12.0f;
        dupA.color[0] = 1.0f; dupA.color[1] = 0.5f; dupA.color[2] = 0.2f;
        dupA.intensity = 0.8f;
        lights.push_back(dupA);

        BwDx7DynamicLight dupB = dupA;
        dupB.radius = 8.0f;
        dupB.intensity = 2.0f;
        lights.push_back(dupB);

        // Add 40 distinct lights at increasing distances from camera focus (0,0,0), plus 1 spot light.
        for (uint32_t i = 0u; i < 40u; ++i) {
            BwDx7DynamicLight l{};
            l.type = (i == 0u) ? kDynamicLightTypeSpot : kDynamicLightTypePoint;
            l.sourceId = 200u + i;
            l.pos[0] = static_cast<float>(i) * 4.0f;
            l.pos[1] = 0.0f;
            l.pos[2] = 2.0f;
            l.radius = 10.0f;
            l.dir[0] = 0.0f; l.dir[1] = 0.0f; l.dir[2] = -2.0f; // normalized to (0,0,-1)
            l.coneCos = 0.8f;
            l.color[0] = 1.0f; l.color[1] = 0.9f; l.color[2] = 0.7f;
            l.intensity = 1.0f;
            lights.push_back(l);
        }

        const float focus[3] = {0.0f, 0.0f, 0.0f};
        DynamicLightsConstants cb{};
        const uint32_t selected = SelectAndPopulateDynamicLights(lights, focus, 1.0f, true, cb);
        EXPECT(selected == kMaxDynamicLights);
        EXPECT(cb.lightInfo[0] == kMaxDynamicLights);
        EXPECT((cb.lightInfo[1] & kDynLightFlagEnabled) != 0u);

        // Merged sourceId=101 must retain intensity 2.0 and max radius 12.0 and rank first!
        EXPECT(std::fabs(cb.posRadius[0][3] - 12.0f) < 1e-4f);
        EXPECT(std::fabs(cb.colorIntensity[0][3] - 2.0f) < 1e-4f);
        EXPECT(cb.dirConeCos[0][3] <= -1.5f); // point light sentinel

        // Spot light (i==0 at origin) must be normalized and retain coneCos == 0.8.
        bool foundSpot = false;
        for (uint32_t i = 0u; i < selected; ++i) {
            if (cb.dirConeCos[i][3] > -1.5f) {
                foundSpot = true;
                EXPECT(std::fabs(cb.dirConeCos[i][2] - (-1.0f)) < 1e-4f);
                EXPECT(std::fabs(cb.dirConeCos[i][3] - 0.8f) < 1e-4f);
            }
        }
        EXPECT(foundSpot);

        // Disabled -> count 0.
        EXPECT(SelectAndPopulateDynamicLights(lights, focus, 1.0f, false, cb) == 0u);
        EXPECT(cb.lightInfo[0] == 0u);
    }

    // 2. Headless WARP tests:
    //    - Generalized world record-replay in Mission & Bunker with Shadows=0, DynamicLights=1
    //    - Late light submission illuminates earlier dark terrain via WorldEnd flush
    //    - Point light distance attenuation + Spot light cone falloff
    //    - Post-WorldEnd 2D GUI quad, Minimap RTT, and additive sprite are 100% excluded
    //    - Duplicate boundaries ignored & diagnostic indices preserved across post-WorldEnd RTT/GUI draws
    {
        const int64_t baselineSurf = Dx7Surface::GetLiveSurfaceCount();
        const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();
        ResetBridgeState();

        IDirectDraw7* dd = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
        if (!dd) return;
        Dx7DirectDraw* ddImpl = static_cast<Dx7DirectDraw*>(dd);
        D3D11BackendOptions opts{};
        opts.forceWarp = true;
        opts.overrideVSync = true;
        opts.vsyncValue = false;
        ddImpl->ConfigureD3D11Backend(opts);
        D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
        EXPECT(backend != nullptr && backend->IsInitialized());

        constexpr uint32_t kW = 128u;
        constexpr uint32_t kH = 128u;
        auto createSurf = [&](uint32_t w, uint32_t h, DWORD caps, PixelFormat fmt) -> IDirectDrawSurface7* {
            DDSURFACEDESC2 d{};
            d.dwSize = sizeof(d);
            d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
            d.dwWidth = w;
            d.dwHeight = h;
            d.ddsCaps.dwCaps = caps;
            d.ddpfPixelFormat = MakePixelFormat(fmt);
            IDirectDrawSurface7* s = nullptr;
            EXPECT(dd->CreateSurface(&d, &s, nullptr) == kDD_OK);
            return s;
        };

        IDirectDrawSurface7* mainRt = createSurf(kW, kH, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* mainZ = createSurf(kW, kH, kDDSCAPS_ZBUFFER, PixelFormat::Z24X8);
        IDirectDrawSurface7* minimapRtt = createSurf(32u, 32u, kDDSCAPS_TEXTURE | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY, PixelFormat::A8R8G8B8);
        EXPECT(mainRt && mainZ && minimapRtt);
        EXPECT(mainRt->AddAttachedSurface(mainZ) == kDD_OK);

        IDirect3D7* d3d = nullptr;
        EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);
        IDirect3DDevice7* devIface = nullptr;
        EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRt, &devIface) == kD3D_OK);
        Dx7Direct3DDevice* dev = Dx7Direct3DDevice::FromInterface(devIface);

        if (dev && backend && mainRt && minimapRtt) {
            ShadowsConfig sc{};
            sc.enabled = false; // Explicitly decoupled from CSM!
            backend->SetShadowsConfigOverride(true, sc);

            GraphicsConfig gc{};
            gc.dynamicLights = true;
            gc.dynamicLightIntensity = 1.0f;
            gc.ssao = false;
            gc.fxaa = false;
            gc.adaptiveFog = false;
            backend->SetGraphicsConfigOverride(true, gc);

            struct WorldVert {
                float x, y, z;
                float nx, ny, nz;
                DWORD diffuse;
            };
            constexpr DWORD kWorldFvf = kD3DFVF_XYZ | kD3DFVF_NORMAL | kD3DFVF_DIFFUSE;

            // Dark ground plane covering x,y in [-32, +32] at z = 0, normal +Z, dark gray (24,24,24).
            const WorldVert groundQuad[6] = {
                {-32.0f, -32.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFF181818u},
                {-32.0f,  32.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFF181818u},
                { 32.0f,  32.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFF181818u},
                {-32.0f, -32.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFF181818u},
                { 32.0f,  32.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFF181818u},
                { 32.0f, -32.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0xFF181818u},
            };

            // Additive sprite quad in bottom-right corner world [16..28, -28..-16] (dark gray 0xFF101010).
            const WorldVert addSprite[6] = {
                {16.0f, -28.0f, 0.2f, 0.0f, 0.0f, 1.0f, 0xFF101010u},
                {16.0f, -16.0f, 0.2f, 0.0f, 0.0f, 1.0f, 0xFF101010u},
                {28.0f, -16.0f, 0.2f, 0.0f, 0.0f, 1.0f, 0xFF101010u},
                {16.0f, -28.0f, 0.2f, 0.0f, 0.0f, 1.0f, 0xFF101010u},
                {28.0f, -16.0f, 0.2f, 0.0f, 0.0f, 1.0f, 0xFF101010u},
                {28.0f, -28.0f, 0.2f, 0.0f, 0.0f, 1.0f, 0xFF101010u},
            };

            // Post-WorldEnd 2D GUI quad in top-left pixels [0..24, 0..24], exact dark gray (32,32,32).
            struct GuiVert {
                float sx, sy, sz, rhw;
                DWORD diffuse;
            };
            const GuiVert guiQuad[6] = {
                { 0.0f,  0.0f, 0.1f, 1.0f, 0xFF202020u},
                {24.0f,  0.0f, 0.1f, 1.0f, 0xFF202020u},
                {24.0f, 24.0f, 0.1f, 1.0f, 0xFF202020u},
                { 0.0f,  0.0f, 0.1f, 1.0f, 0xFF202020u},
                {24.0f, 24.0f, 0.1f, 1.0f, 0xFF202020u},
                { 0.0f, 24.0f, 0.1f, 1.0f, 0xFF202020u},
            };

            // Ortho top-down camera: world x in [-32..+32] -> px [0..128], world y in [-32..+32] -> py [128..0].
            D3DMATRIX idMat = MakeIdentityD3DMatrix();
            D3DMATRIX view = MakeIdentityD3DMatrix();
            view.m[3][2] = -20.0f;
            D3DMATRIX proj = MakeIdentityD3DMatrix();
            proj.m[0][0] = 1.0f / 32.0f;
            proj.m[1][1] = 1.0f / 32.0f;
            proj.m[2][2] = -1.0f / 40.0f;

            auto worldToPx = [](float wx, float wy, uint32_t& px, uint32_t& py) {
                px = static_cast<uint32_t>(std::clamp((wx / 32.0f * 0.5f + 0.5f) * static_cast<float>(kW), 0.0f, static_cast<float>(kW - 1u)));
                py = static_cast<uint32_t>(std::clamp((0.5f - wy / 32.0f * 0.5f) * static_cast<float>(kH), 0.0f, static_cast<float>(kH - 1u)));
            };

            auto readPx = [&](IDirectDrawSurface7* surf, uint32_t px, uint32_t py, uint8_t rgba[4]) -> bool {
                Dx7Surface* impl = Dx7Surface::FromInterface(surf);
                std::vector<uint8_t> rb;
                uint32_t rw = 0u, rh = 0u;
                if (!impl || !impl->GetGpuTexture()) return false;
                if (!backend->ReadbackTexture2D(impl->GetGpuTexture(), 0u, rb, rw, rh)) return false;
                if (px >= rw || py >= rh) return false;
                std::memcpy(rgba, &rb[(py * rw + px) * 4u], 4u);
                return true;
            };

            auto renderWorldWithOptionalLight = [&](SceneMode mode, const BwDx7DynamicLight* lateLight, bool runMinimapRtt) {
                SetBridgeSceneMode(static_cast<uint32_t>(mode));
                devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
                devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &view);
                devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj);
                devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
                devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
                devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
                devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
                devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
                devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
                devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

                EXPECT(devIface->BeginScene() == kD3D_OK);
                EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                // 1. Draw dark 3D ground BEFORE any dynamic light is submitted!
                EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kWorldFvf, const_cast<WorldVert*>(groundQuad), 6u, 0u) == kD3D_OK);
                MarkBridgeWorldGeometryEnd();
                // Duplicate WorldGeometryEnd must be ignored!
                MarkBridgeWorldGeometryEnd();

                // 2. Draw an additive unlit sprite in the world pass (must be excluded from dynamic lights!).
                devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
                devIface->SetRenderState(kD3DRENDERSTATE_SRCBLEND, kD3DBLEND_ONE);
                devIface->SetRenderState(kD3DRENDERSTATE_DESTBLEND, kD3DBLEND_ONE);
                devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, FALSE);
                EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kWorldFvf, const_cast<WorldVert*>(addSprite), 6u, 0u) == kD3D_OK);
                devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
                devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);

                // 3. Submit late dynamic light AFTER terrain draw (like LightFX / particles)!
                if (lateLight) {
                    SubmitBridgeLight(lateLight);
                }

                // 4. Signal WorldEnd -> flushes 3D world BEFORE minimap RTT & 2D GUI!
                MarkBridgeWorldEnd();
                EXPECT(dev->WasWorldEndFlushedInScene());
                // Duplicate WorldEnd must be ignored!
                MarkBridgeWorldEnd();

                // 5. Optional Minimap RTT pass after WorldEnd (must not get lit & must not clobber diagnostic indices!).
                if (runMinimapRtt) {
                    EXPECT(devIface->SetRenderTarget(minimapRtt, 0u) == kD3D_OK);
                    EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                    EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kWorldFvf, const_cast<WorldVert*>(groundQuad), 6u, 0u) == kD3D_OK);
                    EXPECT(devIface->SetRenderTarget(mainRt, 0u) == kD3D_OK);
                }

                // 6. Post-WorldEnd 2D GUI quad in top-left corner [0..24, 0..24] (even with a light near top-left!).
                EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kD3DFVF_XYZRHW | kD3DFVF_DIFFUSE,
                                               const_cast<GuiVert*>(guiQuad), 6u, 0u) == kD3D_OK);
                EXPECT(devIface->EndScene() == kD3D_OK);
            };

            uint32_t cx = 0u, cy = 0u, farX = 0u, farY = 0u, addX = 0u, addY = 0u;
            worldToPx(0.0f, 0.0f, cx, cy);
            worldToPx(-26.0f, -26.0f, farX, farY);
            worldToPx(22.0f, -22.0f, addX, addY);

            // (a) No dynamic lights baseline.
            renderWorldWithOptionalLight(SceneMode::Mission, nullptr, true);
            EXPECT(dev->GetLastFlushedWorldGeometryEndCmdIndex() == 2u);
            EXPECT(dev->GetLastFlushedWorldEndCmdIndex() == 4u);
            EXPECT(dev->GetLastFlushedDynamicLightCount() == 0u);
            uint8_t baseCenter[4]{}, baseGui[4]{}, baseAdd[4]{};
            EXPECT(readPx(mainRt, cx, cy, baseCenter));
            EXPECT(readPx(mainRt, 12u, 12u, baseGui));
            EXPECT(readPx(mainRt, addX, addY, baseAdd));
            EXPECT(PixelNear(baseCenter, 24u, 24u, 24u, 255u, 2u));
            EXPECT(PixelNear(baseGui, 32u, 32u, 32u, 255u, 2u));

            // (b) Nearby warm point light at (0, 0, 3), radius 16, PLUS check additive sprite at (22,-22) & GUI at top-left!
            BwDx7DynamicLight ptLight{};
            ptLight.type = kDynamicLightTypePoint;
            ptLight.sourceId = 501u;
            ptLight.pos[0] = 0.0f; ptLight.pos[1] = 0.0f; ptLight.pos[2] = 3.0f;
            ptLight.radius = 16.0f;
            ptLight.color[0] = 1.0f; ptLight.color[1] = 0.65f; ptLight.color[2] = 0.25f;
            ptLight.intensity = 1.6f;

            renderWorldWithOptionalLight(SceneMode::Mission, &ptLight, true);
            EXPECT(dev->GetLastFlushedWorldGeometryEndCmdIndex() == 2u);
            EXPECT(dev->GetLastFlushedWorldEndCmdIndex() == 4u);
            EXPECT(dev->GetLastFlushedDynamicLightCount() == 1u);

            uint8_t ptCenter[4]{}, ptFar[4]{}, ptGui[4]{}, ptMinimap[4]{};
            EXPECT(readPx(mainRt, cx, cy, ptCenter));
            EXPECT(readPx(mainRt, farX, farY, ptFar));
            EXPECT(readPx(mainRt, 12u, 12u, ptGui));
            EXPECT(readPx(minimapRtt, 16u, 16u, ptMinimap));

            // Lit center brightens strongly with warm R > G > B tint!
            EXPECT(ptCenter[0] > baseCenter[0] + 50u);
            EXPECT(ptCenter[0] > ptCenter[1] && ptCenter[1] > ptCenter[2]);
            // Outside radius stays exact dark baseline!
            EXPECT(PixelNear(ptFar, 24u, 24u, 24u, 255u, 2u));
            // Post-WorldEnd GUI quad & Minimap RTT are completely untouched!
            EXPECT(PixelNear(ptGui, 32u, 32u, 32u, 255u, 2u));
            EXPECT(PixelNear(ptMinimap, 24u, 24u, 24u, 255u, 2u));

            // Also verify point light right over the GUI region (-26, +26) still leaves GUI quad untouched!
            BwDx7DynamicLight guiAreaLight = ptLight;
            guiAreaLight.pos[0] = -26.0f; guiAreaLight.pos[1] = 26.0f; guiAreaLight.pos[2] = 2.0f;
            renderWorldWithOptionalLight(SceneMode::Bunker, &guiAreaLight, false); // Also verifies Bunker recording!
            EXPECT(dev->GetLastFlushedDynamicLightCount() == 1u);
            EXPECT(readPx(mainRt, 12u, 12u, ptGui));
            EXPECT(PixelNear(ptGui, 32u, 32u, 32u, 255u, 2u));

            // Verify additive sprite excluded: place point light on the sprite's left edge x=16.0
            // and sample exact symmetric pixel centers (px=94 -> x=15.25 bare ground, px=97 -> x=16.75 sprite),
            // both 0.75 world units from the light so ground illumination is identical and delta equals unlit +16.
            BwDx7DynamicLight spriteLight = ptLight;
            spriteLight.pos[0] = 16.0f; spriteLight.pos[1] = -22.0f; spriteLight.pos[2] = 2.5f;
            spriteLight.radius = 12.0f;
            renderWorldWithOptionalLight(SceneMode::Mission, &spriteLight, false);
            uint8_t addPx[4]{}, nearGroundPx[4]{};
            uint32_t symY = 0u, dummyX = 0u;
            worldToPx(16.0f, -22.0f, dummyX, symY);
            EXPECT(readPx(mainRt, 94u, symY, nearGroundPx));
            EXPECT(readPx(mainRt, 97u, symY, addPx));
            const int deltaSpriteR = static_cast<int>(addPx[0]) - static_cast<int>(nearGroundPx[0]);
            EXPECT(deltaSpriteR >= 14 && deltaSpriteR <= 18);

            // (c) Directional spot light at (-6, 0, 4) aiming toward (+2, 0, 0), coneCos = 0.85.
            // Compare equidistant points 7 units in front (+1, 0, 0) vs 7 units behind (-13, 0, 0)!
            BwDx7DynamicLight spotLight{};
            spotLight.type = kDynamicLightTypeSpot;
            spotLight.sourceId = 601u;
            spotLight.pos[0] = -6.0f; spotLight.pos[1] = 0.0f; spotLight.pos[2] = 4.0f;
            spotLight.radius = 28.0f;
            spotLight.dir[0] = 8.0f; spotLight.dir[1] = 0.0f; spotLight.dir[2] = -4.0f; // aims toward +X, -Z
            spotLight.coneCos = 0.85f;
            spotLight.color[0] = 0.95f; spotLight.color[1] = 0.95f; spotLight.color[2] = 1.0f;
            spotLight.intensity = 1.8f;

            renderWorldWithOptionalLight(SceneMode::Mission, &spotLight, false);
            uint32_t inConeX = 0u, inConeY = 0u, outConeX = 0u, outConeY = 0u;
            worldToPx(1.0f, 0.0f, inConeX, inConeY);       // 7u in front, directly inside spot beam
            worldToPx(-13.0f, 0.0f, outConeX, outConeY);   // 7u behind (same distance, outside cone!)
            uint8_t pxInCone[4]{}, pxOutCone[4]{};
            EXPECT(readPx(mainRt, inConeX, inConeY, pxInCone));
            EXPECT(readPx(mainRt, outConeX, outConeY, pxOutCone));
            EXPECT(pxInCone[0] > baseCenter[0] + 40u);
            EXPECT(PixelNear(pxOutCone, 24u, 24u, 24u, 255u, 2u));

            backend->SetShadowsConfigOverride(false, ShadowsConfig{});
            backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
        }

        if (devIface) devIface->Release();
        if (d3d) d3d->Release();
        if (minimapRtt) minimapRtt->Release();
        if (mainZ) mainZ->Release();
        if (mainRt) mainRt->Release();
        dd->Release();
        ResetBridgeState();
        EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
        EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
    }
}

void TestStage4SsaoFxaaAndDepthSrvWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    const int64_t baselineSurf = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();
    ResetBridgeState();

    IDirectDraw7* dd = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd) return;
    Dx7DirectDraw* ddImpl = static_cast<Dx7DirectDraw*>(dd);
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);
    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
    EXPECT(backend != nullptr && backend->IsInitialized());
    EXPECT(backend != nullptr && backend->ArePostProcessShadersReady());

    auto createSurf = [&](uint32_t w, uint32_t h, DWORD caps, PixelFormat fmt) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 d{};
        d.dwSize = sizeof(d);
        d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        d.dwWidth = w;
        d.dwHeight = h;
        d.ddsCaps.dwCaps = caps;
        d.ddpfPixelFormat = MakePixelFormat(fmt);
        IDirectDrawSurface7* s = nullptr;
        EXPECT(dd->CreateSurface(&d, &s, nullptr) == kDD_OK);
        return s;
    };

    auto readbackSurf = [&](IDirectDrawSurface7* surf, std::vector<uint8_t>& outRgba, uint32_t& outW, uint32_t& outH) -> bool {
        Dx7Surface* impl = Dx7Surface::FromInterface(surf);
        if (!impl || !impl->GetGpuTexture()) return false;
        return backend->ReadbackTexture2D(impl->GetGpuTexture(), 0u, outRgba, outW, outH);
    };

    // 1. Verify R32_TYPELESS (D32_FLOAT DSV + R32_FLOAT SRV) across Z16/Z24X8/Z32 + Z-buffer Lock/Clear
    //    and non-SRV RTT depth compatibility.
    {
        const PixelFormat fmts[3] = {PixelFormat::Z16, PixelFormat::Z24X8, PixelFormat::Z32};
        for (PixelFormat zf : fmts) {
            IDirectDrawSurface7* zSurf = createSurf(64u, 64u, kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY, zf);
            EXPECT(zSurf != nullptr);
            if (!zSurf) continue;
            Dx7Surface* zImpl = Dx7Surface::FromInterface(zSurf);

            ID3D11DepthStencilView* dsv = backend->EnsureSurfaceDsv(zImpl, /*shaderReadable=*/true);
            ID3D11ShaderResourceView* depthSrv = backend->EnsureSurfaceDepthSrv(zImpl);
            EXPECT(dsv != nullptr);
            EXPECT(depthSrv != nullptr);
            EXPECT(zImpl->GetGpuSrv() == depthSrv);

            if (dsv && depthSrv) {
                D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
                dsv->GetDesc(&dsvDesc);
                EXPECT(dsvDesc.Format == DXGI_FORMAT_D32_FLOAT);

                D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
                depthSrv->GetDesc(&srvDesc);
                EXPECT(srvDesc.Format == DXGI_FORMAT_R32_FLOAT);

                ID3D11Resource* res = nullptr;
                dsv->GetResource(&res);
                EXPECT(res != nullptr);
                if (res) {
                    ID3D11Texture2D* tex2d = nullptr;
                    EXPECT(SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex2d))));
                    if (tex2d) {
                        D3D11_TEXTURE2D_DESC td{};
                        tex2d->GetDesc(&td);
                        EXPECT(td.Format == DXGI_FORMAT_R32_TYPELESS);
                        EXPECT((td.BindFlags & D3D11_BIND_DEPTH_STENCIL) != 0u);
                        EXPECT((td.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0u);
                        tex2d->Release();
                    }
                    res->Release();
                }

                // Clear depth+stencil on upgraded D32_FLOAT DSV must succeed cleanly without D3D11 error.
                const RECT fullRc{0, 0, 64, 64};
                const float zeroCol[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                EXPECT(backend->ClearSurfaceRects(nullptr, dsv, 64u, 64u, &fullRc, 1u, false, zeroCol, true, 1.0f, true, 0u));
            }

            // CPU Lock/Unlock on Z-buffer must stay intact.
            DDSURFACEDESC2 lockDesc{};
            lockDesc.dwSize = sizeof(lockDesc);
            EXPECT(zSurf->Lock(nullptr, &lockDesc, kDDLOCK_WAIT, nullptr) == kDD_OK);
            EXPECT(lockDesc.lpSurface != nullptr);
            EXPECT(zSurf->Unlock(nullptr) == kDD_OK);

            zSurf->Release();
        }
    }

    // 2. Main SSAO + FXAA + Bunker + Minimap RTT + Post-WorldEnd HUD + Resize Lifecycle Tests
    constexpr uint32_t kW = 192u;
    constexpr uint32_t kH = 192u;
    IDirectDrawSurface7* mainRt = createSurf(kW, kH, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainZ = createSurf(kW, kH, kDDSCAPS_ZBUFFER, PixelFormat::Z24X8);
    IDirectDrawSurface7* minimapRtt = createSurf(32u, 32u, kDDSCAPS_TEXTURE | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY, PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* minimapZ = createSurf(32u, 32u, kDDSCAPS_ZBUFFER, PixelFormat::Z24X8);
    EXPECT(mainRt && mainZ && minimapRtt && minimapZ);
    EXPECT(mainRt->AddAttachedSurface(mainZ) == kDD_OK);
    EXPECT(minimapRtt->AddAttachedSurface(minimapZ) == kDD_OK);

    IDirect3D7* d3d = nullptr;
    EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);
    IDirect3DDevice7* devIface = nullptr;
    EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRt, &devIface) == kD3D_OK);

    if (devIface && backend && mainRt && mainZ && minimapRtt) {
        // Main Z-buffer allocated by CreateDevice must already have R32_FLOAT SRV.
        Dx7Surface* mainZImpl = Dx7Surface::FromInterface(mainZ);
        EXPECT(mainZImpl != nullptr && mainZImpl->GetGpuSrv() != nullptr);

        ShadowsConfig sc{};
        sc.enabled = false;
        backend->SetShadowsConfigOverride(true, sc);

        struct PosDiffVert {
            float x, y, z;
            DWORD diffuse;
        };
        struct GuiVert {
            float sx, sy, sz, rhw;
            DWORD diffuse;
        };
        constexpr DWORD kPosDiffFvf = kD3DFVF_XYZ | kD3DFVF_DIFFUSE;
        constexpr DWORD kGuiFvf = kD3DFVF_XYZRHW | kD3DFVF_DIFFUSE;

        // Build LH perspective LookAt camera at (0, -4, 3) looking at (0, 0, 0), up (0, 0, 1).
        D3DMATRIX idMat = MakeIdentityD3DMatrix();
        D3DMATRIX lCornerView = MakeIdentityD3DMatrix();
        // R = (1, 0, 0), U = (0, 0.6, 0.8), F = (0, 0.8, -0.6), E = (0, -4, 3)
        lCornerView.m[0][0] = 1.0f; lCornerView.m[0][1] = 0.0f;  lCornerView.m[0][2] =  0.0f; lCornerView.m[0][3] = 0.0f;
        lCornerView.m[1][0] = 0.0f; lCornerView.m[1][1] = 0.6f;  lCornerView.m[1][2] =  0.8f; lCornerView.m[1][3] = 0.0f;
        lCornerView.m[2][0] = 0.0f; lCornerView.m[2][1] = 0.8f;  lCornerView.m[2][2] = -0.6f; lCornerView.m[2][3] = 0.0f;
        lCornerView.m[3][0] = 0.0f; lCornerView.m[3][1] = 0.0f;  lCornerView.m[3][2] =  5.0f; lCornerView.m[3][3] = 1.0f;

        // LH Perspective FOV 60 deg, aspect 1.0, near 0.5, far 50.0.
        D3DMATRIX perspProj{};
        const float cotHalfFov = 1.7320508f; // 1 / tan(30 deg)
        const float zNear = 0.5f;
        const float zFar = 50.0f;
        perspProj.m[0][0] = cotHalfFov;
        perspProj.m[1][1] = cotHalfFov;
        perspProj.m[2][2] = zFar / (zFar - zNear);
        perspProj.m[2][3] = 1.0f;
        perspProj.m[3][2] = (-zNear * zFar) / (zFar - zNear);

        // 3D right-angle L-corner: light gray (200,200,200) floor (z=0, y in [-3.5, +1.0]) + vertical wall (y=+1.0, z in [0, 2.0]).
        const DWORD kCornerColor = 0xFFC8C8C8u; // (200, 200, 200)
        const PosDiffVert lCornerGeom[12] = {
            // Horizontal floor at z = 0
            {-6.0f, -3.5f, 0.0f, kCornerColor},
            {-6.0f,  1.0f, 0.0f, kCornerColor},
            { 6.0f,  1.0f, 0.0f, kCornerColor},
            {-6.0f, -3.5f, 0.0f, kCornerColor},
            { 6.0f,  1.0f, 0.0f, kCornerColor},
            { 6.0f, -3.5f, 0.0f, kCornerColor},
            // Vertical wall at y = +1.0, z in [0, 2.0]
            {-6.0f,  1.0f, 0.0f, kCornerColor},
            {-6.0f,  1.0f, 2.0f, kCornerColor},
            { 6.0f,  1.0f, 2.0f, kCornerColor},
            {-6.0f,  1.0f, 0.0f, kCornerColor},
            { 6.0f,  1.0f, 2.0f, kCornerColor},
            { 6.0f,  1.0f, 0.0f, kCornerColor},
        };

        // Post-WorldGeometryEnd 3D particle quad in front of the wall (y = 0.0, z in [0.6, 1.4], pure yellow)
        // and a behind-wall red quad (y = 2.0, z in [0.6, 1.4]) that must stay Z-occluded after SSAO!
        const PosDiffVert postGeomParticles[12] = {
            // In front of wall (y = 0.0): must render exact bright yellow (not darkened by SSAO)
            { 1.0f, 0.0f, 0.6f, 0xFFFFFF00u},
            { 1.0f, 0.0f, 1.4f, 0xFFFFFF00u},
            { 2.0f, 0.0f, 1.4f, 0xFFFFFF00u},
            { 1.0f, 0.0f, 0.6f, 0xFFFFFF00u},
            { 2.0f, 0.0f, 1.4f, 0xFFFFFF00u},
            { 2.0f, 0.0f, 0.6f, 0xFFFFFF00u},
            // Behind wall (y = 2.0): must be occluded by wall depth written before WorldGeometryEnd
            {-2.0f, 2.0f, 0.6f, 0xFFFF0000u},
            {-2.0f, 2.0f, 1.4f, 0xFFFF0000u},
            {-1.0f, 2.0f, 1.4f, 0xFFFF0000u},
            {-2.0f, 2.0f, 0.6f, 0xFFFF0000u},
            {-1.0f, 2.0f, 1.4f, 0xFFFF0000u},
            {-1.0f, 2.0f, 0.6f, 0xFFFF0000u},
        };

        // Post-WorldEnd pure white 2D HUD quad [4..36, 68..100] overlapping the corner depth band.
        const GuiVert hudWhiteQuad[6] = {
            { 4.0f,  68.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
            {36.0f,  68.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
            {36.0f, 100.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
            { 4.0f,  68.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
            {36.0f, 100.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
            { 4.0f, 100.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
        };

        auto renderSsaoScene = [&](SceneMode mode, bool ssaoOn, float strength, bool consecutiveBunker, bool runMinimap, std::vector<uint8_t>& outRgba) {
            GraphicsConfig gc{};
            gc.ssao = ssaoOn;
            gc.ssaoStrength = strength;
            gc.fxaa = false;
            gc.dynamicLights = false;
            gc.adaptiveFog = false;
            backend->SetGraphicsConfigOverride(true, gc);

            SetBridgeSceneMode(static_cast<uint32_t>(mode));
            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &lCornerView);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &perspProj);
            devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

            EXPECT(devIface->BeginScene() == kD3D_OK);
            // Sky blue (100, 150, 220), depth = 1.0
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF6496DCu, 1.0f, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(lCornerGeom), 12u, 0u) == kD3D_OK);

            MarkBridgeWorldGeometryEnd();
            MarkBridgeWorldGeometryEnd(); // duplicate ignored

            if (!consecutiveBunker) {
                // Draw particles between WorldGeometryEnd and WorldEnd (tests DSV rebinding after SSAO!).
                EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(postGeomParticles), 12u, 0u) == kD3D_OK);
            }

            MarkBridgeWorldEnd();
            MarkBridgeWorldEnd(); // duplicate ignored

            if (runMinimap) {
                EXPECT(devIface->SetRenderTarget(minimapRtt, 0u) == kD3D_OK);
                EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF102030u, 1.0f, 0u) == kD3D_OK);
                EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(lCornerGeom), 6u, 0u) == kD3D_OK);
                EXPECT(devIface->SetRenderTarget(mainRt, 0u) == kD3D_OK);
            }

            // Post-WorldEnd pure white 2D HUD quad (must NEVER be darkened by SSAO!).
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(hudWhiteQuad), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->EndScene() == kD3D_OK);

            uint32_t rw = 0u, rh = 0u;
            EXPECT(readbackSurf(mainRt, outRgba, rw, rh));
            EXPECT(rw == kW && rh == kH);
        };

        std::vector<uint8_t> imgOff, imgOn, imgStrong, imgBunker;
        const uint64_t ssaoCount0 = backend->GetStats().ssaoPassesRendered;

        // (a) SSAO off baseline
        renderSsaoScene(SceneMode::Mission, false, 0.55f, false, true, imgOff);
        EXPECT(backend->GetStats().ssaoPassesRendered == ssaoCount0);

        // (b) SSAO on (default strength 0.55) with post-WorldGeometryEnd particle + Minimap RTT + HUD
        renderSsaoScene(SceneMode::Mission, true, 0.55f, false, true, imgOn);
        EXPECT(backend->GetStats().ssaoPassesRendered == ssaoCount0 + 1u);

        // (c) SSAO stronger (1.15) to verify configurable SsaoStrength
        renderSsaoScene(SceneMode::Mission, true, 1.15f, false, false, imgStrong);
        EXPECT(backend->GetStats().ssaoPassesRendered == ssaoCount0 + 2u);

        auto pxAt = [&](const std::vector<uint8_t>& img, uint32_t x, uint32_t y) -> const uint8_t* {
            return &img[(y * kW + x) * 4u];
        };

        // Corner crease lies around py ~ 79..84 (0.41..0.44 * 192); find minimum luminance along x = kW/2 near crease [72..92].
        uint8_t minCreaseOff = 255u;
        uint8_t minCreaseOn = 255u;
        uint8_t minCreaseStrong = 255u;
        for (uint32_t y = 72u; y <= 92u; ++y) {
            minCreaseOff = std::min(minCreaseOff, pxAt(imgOff, kW / 2u, y)[0]);
            minCreaseOn = std::min(minCreaseOn, pxAt(imgOn, kW / 2u, y)[0]);
            minCreaseStrong = std::min(minCreaseStrong, pxAt(imgStrong, kW / 2u, y)[0]);
        }

        const uint8_t* openFloorOff = pxAt(imgOff, kW / 2u, 160u);
        const uint8_t* openFloorOn = pxAt(imgOn, kW / 2u, 160u);
        const uint8_t* skyOn = pxAt(imgOn, kW / 2u, 4u);
        const uint8_t* hudOn = pxAt(imgOn, 20u, 84u);

        // Baseline: uniform 200 across both floor and crease.
        EXPECT(minCreaseOff >= 198u && minCreaseOff <= 202u);
        EXPECT(PixelNear(openFloorOff, 200u, 200u, 200u, 255u, 2u));

        // SSAO on: open flat floor stays bright (~200), interior L-corner darkens measurably,
        // stronger SsaoStrength darkens further (without crushing below minAo floor ~70),
        // sky stays exact (100, 150, 220), and post-WorldEnd white HUD stays exact (255, 255, 255)!
        EXPECT(openFloorOn[0] >= 194u);
        EXPECT(minCreaseOn + 15u < openFloorOn[0]);
        EXPECT(minCreaseStrong + 10u < minCreaseOn);
        EXPECT(minCreaseStrong >= 65u); // gentle clamp prevents crushing to pure black
        EXPECT(PixelNear(skyOn, 100u, 150u, 220u, 255u, 1u));
        EXPECT(hudOn[0] == 255u && hudOn[1] == 255u && hudOn[2] == 255u);

        // Post-WorldGeometryEnd front particle at (152, 66) stays pure bright yellow (not darkened by SSAO),
        // and behind-wall red particle around (40..75, 50..70) is 100% depth-occluded by the wall!
        const uint8_t* frontParticlePx = pxAt(imgOn, 152u, 66u);
        EXPECT(frontParticlePx[0] == 255u && frontParticlePx[1] == 255u && frontParticlePx[2] == 0u);
        bool anyRedLeakBehindWall = false;
        for (uint32_t y = 45u; y <= 75u; ++y) {
            for (uint32_t x = 40u; x <= 75u; ++x) {
                const uint8_t* p = pxAt(imgOn, x, y);
                if (p[0] > 230u && p[1] < 40u && p[2] < 40u) {
                    anyRedLeakBehindWall = true;
                }
            }
        }
        EXPECT(!anyRedLeakBehindWall);

        // (c2) Combined Mission frame: CSM (Shadows=1) + DynamicLights=1 + SSAO=1 + FXAA=1 all active together!
        {
            const uint64_t csmPre = backend->GetStats().csmPassesRendered;
            const uint64_t ssaoPre = backend->GetStats().ssaoPassesRendered;
            const uint64_t fxaaPre = backend->GetStats().fxaaPassesRendered;

            ShadowsConfig csmOn{};
            csmOn.enabled = true;
            csmOn.resolution = 1024u;
            backend->SetShadowsConfigOverride(true, csmOn);

            GraphicsConfig allOn{};
            allOn.ssao = true;
            allOn.ssaoStrength = 0.55f;
            allOn.fxaa = true;
            allOn.dynamicLights = true;
            allOn.dynamicLightIntensity = 1.0f;
            allOn.adaptiveFog = false;
            backend->SetGraphicsConfigOverride(true, allOn);

            D3DLIGHT7 sun{};
            sun.dltType = kD3DLIGHT_DIRECTIONAL;
            sun.dcvDiffuse = {1.0f, 1.0f, 1.0f, 1.0f};
            sun.dcvAmbient = {0.3f, 0.3f, 0.3f, 1.0f};
            sun.dvDirection = {0.2f, 0.5f, -0.8f};
            EXPECT(devIface->SetLight(0u, &sun) == kD3D_OK);
            EXPECT(devIface->LightEnable(0u, TRUE) == kD3D_OK);

            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &lCornerView);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &perspProj);
            devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);

            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF6496DCu, 1.0f, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(lCornerGeom), 12u, 0u) == kD3D_OK);
            BwDx7DynamicLight warmPt{};
            warmPt.type = kDynamicLightTypePoint;
            warmPt.sourceId = 901u;
            warmPt.pos[0] = 0.0f; warmPt.pos[1] = -1.0f; warmPt.pos[2] = 1.0f;
            warmPt.radius = 6.0f;
            warmPt.color[0] = 1.0f; warmPt.color[1] = 0.7f; warmPt.color[2] = 0.3f;
            warmPt.intensity = 1.0f;
            SubmitBridgeLight(&warmPt);
            MarkBridgeWorldGeometryEnd();
            MarkBridgeWorldEnd();
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(hudWhiteQuad), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->EndScene() == kD3D_OK);

            Dx7Direct3DDevice* devImpl = Dx7Direct3DDevice::FromInterface(devIface);
            EXPECT(devImpl != nullptr && devImpl->GetLastFlushedDynamicLightCount() == 1u);
            EXPECT(backend->GetStats().csmPassesRendered == csmPre + kCsmCascadeCount);
            EXPECT(backend->GetStats().ssaoPassesRendered == ssaoPre + 1u);
            EXPECT(backend->GetStats().fxaaPassesRendered == fxaaPre + 1u);

            std::vector<uint8_t> combinedImg;
            uint32_t rw = 0u, rh = 0u;
            EXPECT(readbackSurf(mainRt, combinedImg, rw, rh));
            const uint8_t* combinedHud = pxAt(combinedImg, 20u, 84u);
            EXPECT(combinedHud[0] == 255u && combinedHud[1] == 255u && combinedHud[2] == 255u);

            EXPECT(devIface->LightEnable(0u, FALSE) == kD3D_OK);
            backend->SetShadowsConfigOverride(true, sc);
        }

        // (d) Bunker consecutive WorldGeometryEnd + WorldEnd executes SSAO & FXAA exactly once each!
        const uint64_t ssaoPreBunker = backend->GetStats().ssaoPassesRendered;
        const uint64_t fxaaPreBunker = backend->GetStats().fxaaPassesRendered;
        {
            GraphicsConfig gc{};
            gc.ssao = true;
            gc.ssaoStrength = 0.55f;
            gc.fxaa = true;
            gc.dynamicLights = false;
            gc.adaptiveFog = false;
            backend->SetGraphicsConfigOverride(true, gc);

            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));
            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF6496DCu, 1.0f, 0u) == kD3D_OK);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(lCornerGeom), 12u, 0u) == kD3D_OK);
            MarkBridgeWorldGeometryEnd();
            MarkBridgeWorldEnd();
            // Post-WorldEnd HUD
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(hudWhiteQuad), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->EndScene() == kD3D_OK);

            EXPECT(backend->GetStats().ssaoPassesRendered == ssaoPreBunker + 1u);
            EXPECT(backend->GetStats().fxaaPassesRendered == fxaaPreBunker + 1u);
        }

        // (e) Bunker UI-only screen (zero 3D draws, jumps directly to WorldEnd) runs NEITHER SSAO NOR FXAA!
        {
            const uint64_t ssaoPreUi = backend->GetStats().ssaoPassesRendered;
            const uint64_t fxaaPreUi = backend->GetStats().fxaaPassesRendered;
            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));
            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            MarkBridgeWorldEnd();
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(hudWhiteQuad), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->EndScene() == kD3D_OK);
            EXPECT(backend->GetStats().ssaoPassesRendered == ssaoPreUi);
            EXPECT(backend->GetStats().fxaaPassesRendered == fxaaPreUi);
        }

        // 3. FXAA WARP Test: high-contrast 3D diagonal white-on-black triangle before WorldEnd +
        //    crisp 1px vertical 2D HUD line after WorldEnd.
        {
            D3DMATRIX orthoProj = MakeIdentityD3DMatrix();
            // 3D white triangle spanning diagonal from (-0.5, -0.7) to (+0.7, +0.7) on black background.
            const PosDiffVert diagTri[3] = {
                {-0.5f, -0.7f, 0.5f, 0xFFFFFFFFu},
                { 0.7f,  0.7f, 0.5f, 0xFFFFFFFFu},
                { 0.7f, -0.7f, 0.5f, 0xFFFFFFFFu},
            };
            // Crisp 1px-wide vertical white 2D HUD line at x = 20 (pixels [20..21), y in [20..160]).
            // Note: NormalizeFfpVertices applies +0.5f D3D7 pixel-center offset, so sx in [19.5..20.5]
            // covers exact pixel column x = 20 with pixel center 20.5!
            const GuiVert hudLine1px[6] = {
                {19.5f,  20.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
                {20.5f,  20.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
                {20.5f, 160.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
                {19.5f,  20.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
                {20.5f, 160.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
                {19.5f, 160.0f, 0.1f, 1.0f, 0xFFFFFFFFu},
            };

            auto renderFxaaScene = [&](bool fxaaOn, std::vector<uint8_t>& outRgba) {
                GraphicsConfig gc{};
                gc.ssao = false;
                gc.fxaa = fxaaOn;
                gc.dynamicLights = false;
                gc.adaptiveFog = false;
                backend->SetGraphicsConfigOverride(true, gc);

                SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
                devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
                devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &idMat);
                devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &orthoProj);
                devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
                devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
                devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
                devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
                devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
                devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
                devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

                EXPECT(devIface->BeginScene() == kD3D_OK);
                EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
                EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(diagTri), 3u, 0u) == kD3D_OK);
                MarkBridgeWorldGeometryEnd();
                MarkBridgeWorldEnd();

                // Post-WorldEnd 1px vertical 2D HUD line (must stay 100% crisp!).
                devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE);
                EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(hudLine1px), 6u, 0u) == kD3D_OK);
                EXPECT(devIface->EndScene() == kD3D_OK);

                uint32_t rw = 0u, rh = 0u;
                EXPECT(readbackSurf(mainRt, outRgba, rw, rh));
                EXPECT(rw == kW && rh == kH);
            };

            std::vector<uint8_t> fxaaOffImg, fxaaOnImg;
            const uint64_t fxaaCount0 = backend->GetStats().fxaaPassesRendered;
            renderFxaaScene(false, fxaaOffImg);
            EXPECT(backend->GetStats().fxaaPassesRendered == fxaaCount0);

            renderFxaaScene(true, fxaaOnImg);
            EXPECT(backend->GetStats().fxaaPassesRendered == fxaaCount0 + 1u);

            // Count intermediate gray pixels in the 3D diagonal triangle region x in [45..165], y in [25..165].
            auto countGrayPixels = [&](const std::vector<uint8_t>& img) -> uint32_t {
                uint32_t count = 0u;
                for (uint32_t y = 25u; y <= 165u; ++y) {
                    for (uint32_t x = 45u; x <= 165u; ++x) {
                        const uint8_t r = pxAt(img, x, y)[0];
                        if (r >= 12u && r <= 243u) {
                            ++count;
                        }
                    }
                }
                return count;
            };

            const uint32_t grayOff = countGrayPixels(fxaaOffImg);
            const uint32_t grayOn = countGrayPixels(fxaaOnImg);
            EXPECT(grayOff == 0u);
            EXPECT(grayOn >= 40u);

            // Verify solid interior of white triangle and solid black background stay exact.
            const uint8_t* triInterior = pxAt(fxaaOnImg, 145u, 145u);
            const uint8_t* bgEmpty = pxAt(fxaaOnImg, 60u, 35u);
            EXPECT(triInterior[0] == 255u && triInterior[1] == 255u && triInterior[2] == 255u);
            EXPECT(bgEmpty[0] == 0u && bgEmpty[1] == 0u && bgEmpty[2] == 0u);

            // Verify post-WorldEnd 1px vertical 2D HUD line at x=20 is 100% crisp & unblurred!
            for (uint32_t y = 30u; y <= 150u; y += 20u) {
                const uint8_t* pL = pxAt(fxaaOnImg, 19u, y);
                const uint8_t* pC = pxAt(fxaaOnImg, 20u, y);
                const uint8_t* pR = pxAt(fxaaOnImg, 21u, y);
                EXPECT(pL[0] == 0u && pL[1] == 0u && pL[2] == 0u);
                EXPECT(pC[0] == 255u && pC[1] == 255u && pC[2] == 255u);
                EXPECT(pR[0] == 0u && pR[1] == 0u && pR[2] == 0u);
            }
        }

        EXPECT(backend->GetSsaoTargetWidth() == (kW + 1u) / 2u);
        EXPECT(backend->GetSsaoTargetHeight() == (kH + 1u) / 2u);
        EXPECT(backend->GetFxaaScratchWidth() == kW);
        EXPECT(backend->GetFxaaScratchHeight() == kH);

        backend->SetShadowsConfigOverride(false, ShadowsConfig{});
        backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
    }

    if (devIface) devIface->Release();
    if (minimapZ) minimapZ->Release();
    if (minimapRtt) minimapRtt->Release();
    if (mainZ) mainZ->Release();
    if (mainRt) mainRt->Release();

    // 4. Resize / Recreate Lifecycle Test: allocate larger main backbuffer + Z (256x160),
    //    run SSAO + FXAA, verify internal targets resize cleanly, then tear down with zero ref leaks!
    {
        constexpr uint32_t kW2 = 256u;
        constexpr uint32_t kH2 = 160u;
        IDirectDrawSurface7* rt2 = createSurf(kW2, kH2, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* z2 = createSurf(kW2, kH2, kDDSCAPS_ZBUFFER, PixelFormat::Z24X8);
        EXPECT(rt2 && z2);
        EXPECT(rt2->AddAttachedSurface(z2) == kDD_OK);

        IDirect3DDevice7* dev2 = nullptr;
        EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, rt2, &dev2) == kD3D_OK);
        if (dev2 && backend) {
            GraphicsConfig gc{};
            gc.ssao = true;
            gc.ssaoStrength = 0.55f;
            gc.fxaa = true;
            gc.dynamicLights = false;
            gc.adaptiveFog = false;
            backend->SetGraphicsConfigOverride(true, gc);

            D3DMATRIX idMat = MakeIdentityD3DMatrix();
            struct SimpleVert {
                float x, y, z;
                DWORD diffuse;
            };
            const SimpleVert tri[3] = {
                {-0.6f, -0.6f, 0.5f, 0xFFC0C0C0u},
                { 0.0f,  0.6f, 0.5f, 0xFFC0C0C0u},
                { 0.6f, -0.6f, 0.5f, 0xFFC0C0C0u},
            };

            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
            dev2->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            dev2->SetTransform(kD3DTRANSFORMSTATE_VIEW, &idMat);
            dev2->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &idMat);
            dev2->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
            dev2->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            dev2->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            dev2->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            EXPECT(dev2->BeginScene() == kD3D_OK);
            EXPECT(dev2->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF101010u, 1.0f, 0u) == kD3D_OK);
            EXPECT(dev2->DrawPrimitive(kD3DPT_TRIANGLELIST, kD3DFVF_XYZ | kD3DFVF_DIFFUSE, const_cast<SimpleVert*>(tri), 3u, 0u) == kD3D_OK);
            MarkBridgeWorldGeometryEnd();
            MarkBridgeWorldEnd();
            EXPECT(dev2->EndScene() == kD3D_OK);

            EXPECT(backend->GetSsaoTargetWidth() == (kW2 + 1u) / 2u);
            EXPECT(backend->GetSsaoTargetHeight() == (kH2 + 1u) / 2u);
            EXPECT(backend->GetFxaaScratchWidth() == kW2);
            EXPECT(backend->GetFxaaScratchHeight() == kH2);

            backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
            dev2->Release();
        }
        if (z2) z2->Release();
        if (rt2) rt2->Release();
    }

    if (d3d) d3d->Release();
    if (backend) {
        backend->Shutdown();
        EXPECT(backend->GetLastShutdownDeviceRefCount() == 0u);
    }
    dd->Release();
    ResetBridgeState();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

void TestStage4SsaoFlatSlopeNoHorizontalStripes() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    // Regression test for half-res SSAO depth point-sampling texel-boundary aliasing:
    // At 1440p (H=1440 = 32*45, half-res H=720), sampling full-res depth with point UVs
    // at (y_half + 0.5) / 720 lands on exact integer texel boundaries (2*y_half + 1.0),
    // causing 1-ULP rounding flips where dU==centerDepth or dD==centerDepth, snapping the
    // reconstructed normal to face the camera and producing horizontal dark stripes every
    // 45px across sloping terrain. Test both WARP and hardware (when available) at H=1440.
    const bool modes[2] = {true, false};
    for (bool forceWarp : modes) {
        const int64_t baselineSurf = Dx7Surface::GetLiveSurfaceCount();
        const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();
        ResetBridgeState();

        IDirectDraw7* dd = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
        if (!dd) continue;
        Dx7DirectDraw* ddImpl = static_cast<Dx7DirectDraw*>(dd);
        D3D11BackendOptions opts{};
        opts.forceWarp = forceWarp;
        opts.overrideVSync = true;
        opts.vsyncValue = false;
        ddImpl->ConfigureD3D11Backend(opts);
        D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
        if (!backend || !backend->IsInitialized() || !backend->ArePostProcessShadersReady()) {
            dd->Release();
            EXPECT(!forceWarp); // WARP must always initialize
            continue;
        }

        constexpr uint32_t kW = 64u;
        constexpr uint32_t kH = 1440u;

        auto createSurf = [&](uint32_t w, uint32_t h, DWORD caps, PixelFormat fmt) -> IDirectDrawSurface7* {
            DDSURFACEDESC2 d{};
            d.dwSize = sizeof(d);
            d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
            d.dwWidth = w;
            d.dwHeight = h;
            d.ddsCaps.dwCaps = caps;
            d.ddpfPixelFormat = MakePixelFormat(fmt);
            IDirectDrawSurface7* s = nullptr;
            EXPECT(dd->CreateSurface(&d, &s, nullptr) == kDD_OK);
            return s;
        };

        IDirectDrawSurface7* mainRt = createSurf(kW, kH, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* mainZ = createSurf(kW, kH, kDDSCAPS_ZBUFFER, PixelFormat::Z24X8);
        EXPECT(mainRt && mainZ);
        if (mainRt && mainZ) {
            EXPECT(mainRt->AddAttachedSurface(mainZ) == kDD_OK);
        }

        IDirect3D7* d3d = nullptr;
        EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);
        IDirect3DDevice7* devIface = nullptr;
        if (d3d && mainRt) {
            EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRt, &devIface) == kD3D_OK);
        }

        if (devIface && mainRt) {
            ShadowsConfig sc{};
            sc.enabled = false;
            backend->SetShadowsConfigOverride(true, sc);

            TerrainConfig tc{};
            tc.microDetail = false;
            tc.grassQuality = 0u;
            backend->SetTerrainConfigOverride(true, tc);

            GraphicsConfig gc{};
            gc.ssao = true;
            gc.ssaoStrength = 0.55f;
            gc.fxaa = false;
            gc.dynamicLights = false;
            gc.adaptiveFog = false;
            backend->SetGraphicsConfigOverride(true, gc);

            // RTS-style camera pitching down ~30 deg over a large flat z=0 ground plane.
            D3DMATRIX idMat = MakeIdentityD3DMatrix();
            D3DMATRIX viewMat = MakeIdentityD3DMatrix();
            // Camera at (0, 0, 25) looking along F=(0, 0.866, -0.5), U=(0, 0.5, 0.866), R=(1, 0, 0)
            viewMat.m[0][0] = 1.0f; viewMat.m[0][1] = 0.0f;       viewMat.m[0][2] =  0.0f;       viewMat.m[0][3] = 0.0f;
            viewMat.m[1][0] = 0.0f; viewMat.m[1][1] = 0.5f;       viewMat.m[1][2] =  0.8660254f; viewMat.m[1][3] = 0.0f;
            viewMat.m[2][0] = 0.0f; viewMat.m[2][1] = 0.8660254f; viewMat.m[2][2] = -0.5f;       viewMat.m[2][3] = 0.0f;
            viewMat.m[3][0] = 0.0f; viewMat.m[3][1] = -21.650635f; viewMat.m[3][2] = 12.5f;      viewMat.m[3][3] = 1.0f;

            D3DMATRIX projMat{};
            const float cotHalfFov = 1.7320508f; // 60 deg vertical FOV
            const float aspect = static_cast<float>(kW) / static_cast<float>(kH);
            const float zNear = 1.0f;
            const float zFar = 500.0f;
            projMat.m[0][0] = cotHalfFov / aspect;
            projMat.m[1][1] = cotHalfFov;
            projMat.m[2][2] = zFar / (zFar - zNear);
            projMat.m[2][3] = 1.0f;
            projMat.m[3][2] = (-zNear * zFar) / (zFar - zNear);

            struct GroundVert {
                float x, y, z;
                DWORD diffuse;
            };
            constexpr DWORD kGroundFvf = kD3DFVF_XYZ | kD3DFVF_DIFFUSE;
            const DWORD kGroundCol = 0xFFC8C8C8u; // (200, 200, 200)
            const GroundVert ground[6] = {
                {-200.0f,   1.0f, 0.0f, kGroundCol},
                {-200.0f, 400.0f, 0.0f, kGroundCol},
                { 200.0f, 400.0f, 0.0f, kGroundCol},
                {-200.0f,   1.0f, 0.0f, kGroundCol},
                { 200.0f, 400.0f, 0.0f, kGroundCol},
                { 200.0f,   1.0f, 0.0f, kGroundCol},
            };

            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &viewMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &projMat);
            devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF6496DCu, 1.0f, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGroundFvf, const_cast<GroundVert*>(ground), 6u, 0u) == kD3D_OK);
            MarkBridgeWorldGeometryEnd();
            MarkBridgeWorldEnd();
            EXPECT(devIface->EndScene() == kD3D_OK);

            std::vector<uint8_t> rgba;
            uint32_t rw = 0u, rh = 0u;
            Dx7Surface* rtImpl = Dx7Surface::FromInterface(mainRt);
            EXPECT(rtImpl && rtImpl->GetGpuTexture() && backend->ReadbackTexture2D(rtImpl->GetGpuTexture(), 0u, rgba, rw, rh));
            EXPECT(rw == kW && rh == kH);

            if (rw == kW && rh == kH) {
                // Interior ground rows (well below horizon and above near clip) must stay completely
                // uniform at ~200 with zero dark horizontal stripe dropouts across all 1440 rows.
                uint32_t minRowLuma = 255u;
                uint32_t worstRow = 0u;
                uint32_t checkedRows = 0u;
                for (uint32_t y = 300u; y <= 1300u; ++y) {
                    uint32_t sum = 0u;
                    for (uint32_t x = 8u; x < kW - 8u; ++x) {
                        const uint8_t* p = &rgba[(static_cast<size_t>(y) * kW + x) * 4u];
                        sum += p[0];
                    }
                    const uint32_t avg = sum / (kW - 16u);
                    if (avg < minRowLuma) {
                        minRowLuma = avg;
                        worstRow = y;
                    }
                    ++checkedRows;
                }
                if (minRowLuma < 197u) {
                    std::fprintf(stderr, "SSAO 1440p flat-slope stripe detected (%s): worstRow=%u avgLuma=%u (expected >=197)\n",
                                 forceWarp ? "WARP" : "HW",
                                 static_cast<unsigned>(worstRow),
                                 static_cast<unsigned>(minRowLuma));
                }
                EXPECT(checkedRows == 1001u);
                EXPECT(minRowLuma >= 197u);
            }

            backend->SetShadowsConfigOverride(false, ShadowsConfig{});
            backend->SetTerrainConfigOverride(false, TerrainConfig{});
            backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
            devIface->Release();
        }

        if (d3d) d3d->Release();
        if (mainZ) mainZ->Release();
        if (mainRt) mainRt->Release();
        backend->Shutdown();
        dd->Release();

        EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
        EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
        ResetBridgeState();
    }
}

void TestStage4LootOverlayProjectionAndWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    // 1. Pure ProjectLootMarkerToScreen unit tests
    {
        // Camera at (0, -5, 0) looking along +Y with +Z up, +X right:
        // view maps (wx, wy, wz) -> (wx, wz, wy + 5).
        D3DMATRIX view = MakeIdentityD3DMatrix();
        view.m[0][0] = 1.0f; view.m[0][1] = 0.0f; view.m[0][2] = 0.0f; view.m[0][3] = 0.0f;
        view.m[1][0] = 0.0f; view.m[1][1] = 0.0f; view.m[1][2] = 1.0f; view.m[1][3] = 0.0f;
        view.m[2][0] = 0.0f; view.m[2][1] = 1.0f; view.m[2][2] = 0.0f; view.m[2][3] = 0.0f;
        view.m[3][0] = 0.0f; view.m[3][1] = 0.0f; view.m[3][2] = 5.0f; view.m[3][3] = 1.0f;

        // LH perspective: FOV 90 deg (cot = 1.0), aspect 1.0, near = 1.0, far = 100.0
        D3DMATRIX proj{};
        const float zNear = 1.0f;
        const float zFar = 100.0f;
        proj.m[0][0] = 1.0f;
        proj.m[1][1] = 1.0f;
        proj.m[2][2] = zFar / (zFar - zNear);
        proj.m[2][3] = 1.0f;
        proj.m[3][2] = (-zNear * zFar) / (zFar - zNear);

        const D3DVIEWPORT7 vp{0u, 0u, 800u, 600u, 0.0f, 1.0f};
        float sx = -1.0f, sy = -1.0f;

        // Center point (0, 0, 0) -> view (0, 0, 5) -> ndc (0, 0) -> (400, 300)
        const float centerPos[3] = {0.0f, 0.0f, 0.0f};
        EXPECT(ProjectLootMarkerToScreen(centerPos, view, proj, vp, sx, sy));
        EXPECT(std::fabs(sx - 400.0f) < 1.0e-3f);
        EXPECT(std::fabs(sy - 300.0f) < 1.0e-3f);

        // Off-center (+2.5, 0, +2.5) -> view (2.5, 2.5, 5) -> ndc (+0.5, +0.5) -> (600, 150)
        const float offCenterPos[3] = {2.5f, 0.0f, 2.5f};
        EXPECT(ProjectLootMarkerToScreen(offCenterPos, view, proj, vp, sx, sy));
        EXPECT(std::fabs(sx - 600.0f) < 1.0e-3f);
        EXPECT(std::fabs(sy - 150.0f) < 1.0e-3f);

        // Non-zero viewport offset (dwX=40, dwY=20, 800x600)
        const D3DVIEWPORT7 offsetVp{40u, 20u, 800u, 600u, 0.0f, 1.0f};
        const float bottomLeftPos[3] = {-2.5f, 0.0f, -2.5f}; // ndc (-0.5, -0.5) -> (40+200, 20+450)
        EXPECT(ProjectLootMarkerToScreen(bottomLeftPos, view, proj, offsetVp, sx, sy));
        EXPECT(std::fabs(sx - 240.0f) < 1.0e-3f);
        EXPECT(std::fabs(sy - 470.0f) < 1.0e-3f);

        // Behind camera (wy = -10 -> viewZ = -5, clip.w = -5 <= 1e-4f) -> rejected
        const float behindPos[3] = {0.0f, -10.0f, 0.0f};
        EXPECT(!ProjectLootMarkerToScreen(behindPos, view, proj, vp, sx, sy));

        // On camera plane (wy = -5 -> clip.w = 0) -> rejected
        const float onPlanePos[3] = {0.0f, -5.0f, 0.0f};
        EXPECT(!ProjectLootMarkerToScreen(onPlanePos, view, proj, vp, sx, sy));

        // Closer than near plane (wy = -4.5 -> viewZ = 0.5 < zNear=1.0 -> clip.z < 0) -> rejected
        const float beforeNearPos[3] = {0.0f, -4.5f, 0.0f};
        EXPECT(!ProjectLootMarkerToScreen(beforeNearPos, view, proj, vp, sx, sy));

        // Beyond far plane (wy = 120 -> viewZ = 125 > zFar=100 -> clip.z > clip.w) -> rejected
        const float beyondFarPos[3] = {0.0f, 120.0f, 0.0f};
        EXPECT(!ProjectLootMarkerToScreen(beyondFarPos, view, proj, vp, sx, sy));

        // Far outside viewport horizontally (ndcX = +2.0 -> sx = 1200) -> rejected
        const float offScreenPos[3] = {10.0f, 0.0f, 0.0f};
        EXPECT(!ProjectLootMarkerToScreen(offScreenPos, view, proj, vp, sx, sy));

        // Slightly past edge within margin (ndcX = 1.01 -> sx = 804 <= 800 + 20) -> accepted
        const float nearEdgePos[3] = {5.05f, 0.0f, 0.0f};
        EXPECT(ProjectLootMarkerToScreen(nearEdgePos, view, proj, vp, sx, sy));
        EXPECT(std::fabs(sx - 804.0f) < 1.0e-2f);

        // NaN, Inf, null pointer, and zero-sized viewport -> rejected
        const float nanPos[3] = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};
        const float infPos[3] = {0.0f, std::numeric_limits<float>::infinity(), 0.0f};
        EXPECT(!ProjectLootMarkerToScreen(nanPos, view, proj, vp, sx, sy));
        EXPECT(!ProjectLootMarkerToScreen(infPos, view, proj, vp, sx, sy));
        EXPECT(!ProjectLootMarkerToScreen(nullptr, view, proj, vp, sx, sy));
        const D3DVIEWPORT7 zeroVp{0u, 0u, 0u, 600u, 0.0f, 1.0f};
        EXPECT(!ProjectLootMarkerToScreen(centerPos, view, proj, zeroVp, sx, sy));
    }

    // 2. Headless WARP Render Tests (Stage 4 S4-07 Loot Overlay)
    ResetBridgeState();
    const int64_t baselineSurf = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    IDirectDraw7* dd = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
    EXPECT(dd != nullptr);
    if (!dd) return;

    Dx7DirectDraw* ddImpl = static_cast<Dx7DirectDraw*>(dd);
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.debugLayer = false;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);
    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
    EXPECT(backend != nullptr && backend->IsInitialized());
    EXPECT(backend != nullptr && backend->AreLootOverlayShadersReady());

    auto createSurf = [&](uint32_t w, uint32_t h, DWORD caps, PixelFormat fmt) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 d{};
        d.dwSize = sizeof(d);
        d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        d.dwWidth = w;
        d.dwHeight = h;
        d.ddsCaps.dwCaps = caps;
        d.ddpfPixelFormat = MakePixelFormat(fmt);
        IDirectDrawSurface7* s = nullptr;
        EXPECT(dd->CreateSurface(&d, &s, nullptr) == kDD_OK);
        return s;
    };

    auto readbackSurf = [&](IDirectDrawSurface7* surf, std::vector<uint8_t>& outRgba, uint32_t& outW, uint32_t& outH) -> bool {
        Dx7Surface* impl = Dx7Surface::FromInterface(surf);
        if (!impl || !impl->GetGpuTexture()) return false;
        return backend->ReadbackTexture2D(impl->GetGpuTexture(), 0u, outRgba, outW, outH);
    };

    constexpr uint32_t kW = 192u;
    constexpr uint32_t kH = 192u;
    IDirectDrawSurface7* mainRt = createSurf(kW, kH, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainZ = createSurf(kW, kH, kDDSCAPS_ZBUFFER, PixelFormat::Z24X8);
    IDirectDrawSurface7* minimapRtt = createSurf(32u, 32u, kDDSCAPS_TEXTURE | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY, PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* minimapZ = createSurf(32u, 32u, kDDSCAPS_ZBUFFER, PixelFormat::Z24X8);
    EXPECT(mainRt && mainZ && minimapRtt && minimapZ);
    EXPECT(mainRt->AddAttachedSurface(mainZ) == kDD_OK);
    EXPECT(minimapRtt->AddAttachedSurface(minimapZ) == kDD_OK);

    IDirect3D7* d3d = nullptr;
    EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);
    IDirect3DDevice7* devIface = nullptr;
    EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRt, &devIface) == kD3D_OK);

    if (devIface && backend && mainRt && mainZ && minimapRtt) {
        Dx7Direct3DDevice* devImpl = Dx7Direct3DDevice::FromInterface(devIface);
        EXPECT(devImpl != nullptr);

        struct PosDiffVert {
            float x, y, z;
            DWORD diffuse;
        };
        struct GuiVert {
            float sx, sy, sz, rhw;
            DWORD diffuse;
        };
        constexpr DWORD kPosDiffFvf = kD3DFVF_XYZ | kD3DFVF_DIFFUSE;
        constexpr DWORD kGuiFvf = kD3DFVF_XYZRHW | kD3DFVF_DIFFUSE;

        // Camera at (0, -5, 0) looking along +Y, +Z up, +X right.
        D3DMATRIX idMat = MakeIdentityD3DMatrix();
        D3DMATRIX missionView = MakeIdentityD3DMatrix();
        missionView.m[0][0] = 1.0f; missionView.m[0][1] = 0.0f; missionView.m[0][2] = 0.0f; missionView.m[0][3] = 0.0f;
        missionView.m[1][0] = 0.0f; missionView.m[1][1] = 0.0f; missionView.m[1][2] = 1.0f; missionView.m[1][3] = 0.0f;
        missionView.m[2][0] = 0.0f; missionView.m[2][1] = 1.0f; missionView.m[2][2] = 0.0f; missionView.m[2][3] = 0.0f;
        missionView.m[3][0] = 0.0f; missionView.m[3][1] = 0.0f; missionView.m[3][2] = 5.0f; missionView.m[3][3] = 1.0f;

        D3DMATRIX missionProj{};
        const float zNear = 1.0f;
        const float zFar = 100.0f;
        missionProj.m[0][0] = 1.0f;
        missionProj.m[1][1] = 1.0f;
        missionProj.m[2][2] = zFar / (zFar - zNear);
        missionProj.m[2][3] = 1.0f;
        missionProj.m[3][2] = (-zNear * zFar) / (zFar - zNear);

        // Distinct minimap camera (translated + scaled) to verify RTT draws never corrupt Mission camera.
        D3DMATRIX minimapView = MakeIdentityD3DMatrix();
        minimapView.m[3][0] = 50.0f;
        minimapView.m[3][1] = -30.0f;
        minimapView.m[3][2] = 20.0f;
        D3DMATRIX minimapProj = MakeIdentityD3DMatrix();

        // High-contrast 3D white diagonal triangle on left side of screen (x in [-4.5..-1.5], z in [-3..+3], y=0)
        // so FXAA measurably smooths its diagonal edge while markers sit on clean mid-gray right side.
        const PosDiffVert diagWorldTri[3] = {
            {-4.5f, 0.0f, -3.0f, 0xFFFFFFFFu},
            {-1.5f, 0.0f,  3.0f, 0xFFFFFFFFu},
            {-1.5f, 0.0f, -3.0f, 0xFFFFFFFFu},
        };

        // Crate at world (+0.416667, 0.0, 0.0) -> ndcX = +0.083333 -> sx = 104.0, sy = 96.0
        // Item  at world (+2.916667, 0.0, 0.0) -> ndcX = +0.583333 -> sx = 152.0, sy = 96.0
        const BwDx7LootMarker kTwoMarkers[2] = {
            {{0.4166667f, 0.0f, 0.0f}, kLootMarkerKindCrate},
            {{2.9166667f, 0.0f, 0.0f}, kLootMarkerKindItem},
        };

        const D3DVIEWPORT7 mainVp{0u, 0u, kW, kH, 0.0f, 1.0f};
        float crateSx = 0.0f, crateSy = 0.0f;
        float itemSx = 0.0f, itemSy = 0.0f;
        EXPECT(ProjectLootMarkerToScreen(kTwoMarkers[0].pos, missionView, missionProj, mainVp, crateSx, crateSy));
        EXPECT(ProjectLootMarkerToScreen(kTwoMarkers[1].pos, missionView, missionProj, mainVp, itemSx, itemSy));
        const uint32_t cratePx = static_cast<uint32_t>(std::floor(crateSx));
        const uint32_t cratePy = static_cast<uint32_t>(std::floor(crateSy));
        const uint32_t itemPx = static_cast<uint32_t>(std::floor(itemSx));
        const uint32_t itemPy = static_cast<uint32_t>(std::floor(itemSy));
        EXPECT(cratePx == 104u && cratePy == 96u);
        EXPECT(itemPx == 152u && itemPy == 96u);

        // Post-WorldEnd pure magenta 2D HUD quad covering [106..124, 86..106] (right half of crate!).
        // Note: NormalizeFfpVertices adds +0.5f D3D7 pixel-center offset, so sx in [105.5..123.5] covers pixels [106..123].
        const GuiVert hudOverlapQuad[6] = {
            {105.5f,  85.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {123.5f,  85.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {123.5f, 105.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {105.5f,  85.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {123.5f, 105.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {105.5f, 105.5f, 0.1f, 1.0f, 0xFFFF00FFu},
        };

        auto pxAt = [&](const std::vector<uint8_t>& img, uint32_t x, uint32_t y) -> const uint8_t* {
            return &img[(y * kW + x) * 4u];
        };

        auto renderLootFrame = [&](
            SceneMode mode,
            bool fxaaOn,
            bool dynLightsOn,
            bool midSceneFlushRtt,
            bool drawHudOverlap,
            bool callWorldEnd,
            const BwDx7LootMarker* markers,
            uint32_t markerCount,
            bool skipSubmitCall,
            std::vector<uint8_t>& outRgba
        ) {
            ShadowsConfig sc{};
            sc.enabled = false;
            backend->SetShadowsConfigOverride(true, sc);

            GraphicsConfig gc{};
            gc.ssao = false;
            gc.fxaa = fxaaOn;
            gc.dynamicLights = dynLightsOn;
            gc.adaptiveFog = false;
            backend->SetGraphicsConfigOverride(true, gc);

            SetBridgeSceneMode(static_cast<uint32_t>(mode));
            SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &missionView);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &missionProj);
            devIface->SetViewport(const_cast<D3DVIEWPORT7*>(&mainVp));
            devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

            EXPECT(devIface->BeginScene() == kD3D_OK);
            // Mid-gray background (140, 140, 140) so bright gold/cyan fills AND dark #101216 outlines both contrast strongly!
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF8C8C8Cu, 1.0f, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(diagWorldTri), 3u, 0u) == kD3D_OK);

            if (midSceneFlushRtt) {
                EXPECT(devIface->SetRenderTarget(minimapRtt, 0u) == kD3D_OK);
                devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &minimapView);
                devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &minimapProj);
                EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF102030u, 1.0f, 0u) == kD3D_OK);
                EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(diagWorldTri), 3u, 0u) == kD3D_OK);
                EXPECT(devIface->SetRenderTarget(mainRt, 0u) == kD3D_OK);
            }

            if (!skipSubmitCall) {
                SubmitBridgeLootMarkers(markers, markerCount);
            }

            if (callWorldEnd) {
                MarkBridgeWorldGeometryEnd();
                MarkBridgeWorldEnd();
                MarkBridgeWorldEnd(); // duplicate in same scene must be ignored
            }

            if (drawHudOverlap) {
                devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE);
                EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(hudOverlapQuad), 6u, 0u) == kD3D_OK);
            }

            EXPECT(devIface->EndScene() == kD3D_OK);

            uint32_t rw = 0u, rh = 0u;
            EXPECT(readbackSurf(mainRt, outRgba, rw, rh));
            EXPECT(rw == kW && rh == kH);
        };

        // (a) All effects disabled (Fxaa=0, Ssao=0, DynamicLights=0, ShadowMap=0) -> immediate path renders markers cleanly!
        std::vector<uint8_t> imgEffectsOff;
        const uint64_t overlayPasses0 = backend->GetStats().lootOverlayPassesRendered;
        const uint64_t overlayMarkers0 = backend->GetStats().lootMarkersRendered;
        renderLootFrame(SceneMode::Mission, false, false, false, false, true, kTwoMarkers, 2u, false, imgEffectsOff);
        EXPECT(backend->GetStats().lootOverlayPassesRendered == overlayPasses0 + 1u);
        EXPECT(backend->GetStats().lootMarkersRendered == overlayMarkers0 + 2u);

        // Verify distinct Crate (warm gold #FFD24A + dark outline + corner brackets) vs Ground Item (cyan/mint #52F2D6 + dark outline, no brackets).
        const uint8_t* crateCenter = pxAt(imgEffectsOff, cratePx, cratePy);
        const uint8_t* itemCenter = pxAt(imgEffectsOff, itemPx, itemPy);
        // Crate center: warm gold/amber (~250, 207, 77)
        EXPECT(crateCenter[0] > 235u && crateCenter[1] >= 195u && crateCenter[1] <= 220u && crateCenter[2] < 90u);
        // Item center: crisp cyan/mint (~84, 238, 211)
        EXPECT(itemCenter[0] < 100u && itemCenter[1] > 225u && itemCenter[2] > 200u);

        // Dark #101216 outline ring around crate diamond (at distance 5 px from center: crateDiamondIn=4.125, crateDiamondOut=5.625).
        const uint8_t* crateOutlinePx = pxAt(imgEffectsOff, cratePx - 5u, cratePy);
        EXPECT(crateOutlinePx[0] < 65u && crateOutlinePx[1] < 65u && crateOutlinePx[2] < 65u);

        // Dark #101216 outline ring around item diamond (at distance 4 px from center: itemDiamondIn=3.15, itemDiamondOut=4.5).
        const uint8_t* itemOutlinePx = pxAt(imgEffectsOff, itemPx - 4u, itemPy);
        EXPECT(itemOutlinePx[0] < 65u && itemOutlinePx[1] < 65u && itemOutlinePx[2] < 65u);

        // Crate outer top-left corner bracket at (cratePx - 10, cratePy - 10) is warm gold, while item has NO brackets!
        const uint8_t* crateBracketPx = pxAt(imgEffectsOff, cratePx - 10u, cratePy - 10u);
        const uint8_t* itemCornerBgPx = pxAt(imgEffectsOff, itemPx - 10u, itemPy - 10u);
        EXPECT(crateBracketPx[0] > 225u && crateBracketPx[1] >= 185u && crateBracketPx[2] < 100u);
        EXPECT(PixelNear(itemCornerBgPx, 140u, 140u, 140u, 255u, 1u));

        // (b) FXAA=1 + Post-WorldEnd HUD overlap: verify FXAA smooths 3D triangle, does NOT blur markers
        //     (bit-for-bit identical item & unoccluded crate pixels vs FXAA=0!), and HUD cleanly overwrites markers!
        std::vector<uint8_t> imgFxaaHud;
        const uint64_t fxaaPre = backend->GetStats().fxaaPassesRendered;
        const uint64_t overlayPreB = backend->GetStats().lootOverlayPassesRendered;
        renderLootFrame(SceneMode::Mission, true, false, false, true, true, kTwoMarkers, 2u, false, imgFxaaHud);
        EXPECT(backend->GetStats().fxaaPassesRendered == fxaaPre + 1u);
        EXPECT(backend->GetStats().lootOverlayPassesRendered == overlayPreB + 1u);

        // Confirm FXAA actually smoothed the 3D diagonal triangle on the left side (x in [10..70], y in [30..160]).
        auto countTriAntiAliased = [&](const std::vector<uint8_t>& img) -> uint32_t {
            uint32_t count = 0u;
            for (uint32_t y = 30u; y <= 160u; ++y) {
                for (uint32_t x = 10u; x <= 70u; ++x) {
                    const uint8_t r = pxAt(img, x, y)[0];
                    if (r > 145u && r < 250u) {
                        ++count;
                    }
                }
            }
            return count;
        };
        EXPECT(countTriAntiAliased(imgEffectsOff) == 0u);
        EXPECT(countTriAntiAliased(imgFxaaHud) >= 20u);

        // Item marker bounding box [itemPx-14 .. itemPx+14, itemPy-14 .. itemPy+14] must be BIT-FOR-BIT
        // identical between FXAA=0 and FXAA=1 (proves overlay ran strictly AFTER FXAA with zero blur!).
        bool itemBitExactAfterFxaa = true;
        for (uint32_t y = itemPy - 14u; y <= itemPy + 14u && itemBitExactAfterFxaa; ++y) {
            for (uint32_t x = itemPx - 14u; x <= itemPx + 14u; ++x) {
                const uint8_t* a = pxAt(imgEffectsOff, x, y);
                const uint8_t* b = pxAt(imgFxaaHud, x, y);
                if (a[0] != b[0] || a[1] != b[1] || a[2] != b[2]) {
                    itemBitExactAfterFxaa = false;
                    break;
                }
            }
        }
        EXPECT(itemBitExactAfterFxaa);

        // Unoccluded left half of crate [cratePx-13 .. cratePx, cratePy-13 .. cratePy+13] is also BIT-FOR-BIT identical!
        bool crateLeftBitExact = true;
        for (uint32_t y = cratePy - 13u; y <= cratePy + 13u && crateLeftBitExact; ++y) {
            for (uint32_t x = cratePx - 13u; x <= cratePx; ++x) {
                const uint8_t* a = pxAt(imgEffectsOff, x, y);
                const uint8_t* b = pxAt(imgFxaaHud, x, y);
                if (a[0] != b[0] || a[1] != b[1] || a[2] != b[2]) {
                    crateLeftBitExact = false;
                    break;
                }
            }
        }
        EXPECT(crateLeftBitExact);

        // Post-WorldEnd 2D HUD quad [107..122, 87..104] overwrites right half of crate with exact crisp magenta (255, 0, 255)!
        bool hudOverwroteCleanly = true;
        for (uint32_t y = 87u; y <= 104u && hudOverwroteCleanly; ++y) {
            for (uint32_t x = 107u; x <= 122u; ++x) {
                const uint8_t* p = pxAt(imgFxaaHud, x, y);
                if (p[0] != 255u || p[1] != 0u || p[2] != 255u) {
                    hudOverwroteCleanly = false;
                    break;
                }
            }
        }
        EXPECT(hudOverwroteCleanly);

        // (c) Mid-scene flush (SetRenderTarget to minimapRtt and back before WorldEnd, empty queue at WorldEnd):
        //     Mission camera must survive the mid-scene flush and render markers at exact same screen positions!
        std::vector<uint8_t> imgMidFlush;
        const uint64_t midFlushesBefore = devImpl->GetMidSceneFlushCount();
        const uint64_t overlayPreC = backend->GetStats().lootOverlayPassesRendered;
        renderLootFrame(SceneMode::Mission, true, true, true, false, true, kTwoMarkers, 2u, false, imgMidFlush);
        EXPECT(devImpl->GetMidSceneFlushCount() == midFlushesBefore + 1u);
        EXPECT(backend->GetStats().lootOverlayPassesRendered == overlayPreC + 1u);
        EXPECT(PixelNear(pxAt(imgMidFlush, cratePx, cratePy), crateCenter[0], crateCenter[1], crateCenter[2], 255u, 1u));
        EXPECT(PixelNear(pxAt(imgMidFlush, itemPx, itemPy), itemCenter[0], itemCenter[1], itemCenter[2], 255u, 1u));

        // (d) Zero markers when count == 0 AND zero stale markers on next frame without SubmitBridgeLootMarkers!
        std::vector<uint8_t> imgEmpty, imgNoSubmitNextFrame;
        const uint64_t overlayPreD = backend->GetStats().lootOverlayPassesRendered;
        renderLootFrame(SceneMode::Mission, false, false, false, false, true, nullptr, 0u, false, imgEmpty);
        EXPECT(backend->GetStats().lootOverlayPassesRendered == overlayPreD);
        EXPECT(PixelNear(pxAt(imgEmpty, cratePx, cratePy), 140u, 140u, 140u, 255u, 1u));
        EXPECT(PixelNear(pxAt(imgEmpty, itemPx, itemPy), 140u, 140u, 140u, 255u, 1u));

        // Submit markers in one frame, then next frame skips SubmitBridgeLootMarkers -> BeginBridgeFrame clears stale markers!
        std::vector<uint8_t> imgSeed;
        renderLootFrame(SceneMode::Mission, false, false, false, false, true, kTwoMarkers, 2u, false, imgSeed);
        const uint64_t overlayPreStale = backend->GetStats().lootOverlayPassesRendered;
        renderLootFrame(SceneMode::Mission, false, false, false, false, true, nullptr, 0u, true, imgNoSubmitNextFrame);
        EXPECT(backend->GetStats().lootOverlayPassesRendered == overlayPreStale);
        EXPECT(PixelNear(pxAt(imgNoSubmitNextFrame, cratePx, cratePy), 140u, 140u, 140u, 255u, 1u));
        EXPECT(PixelNear(pxAt(imgNoSubmitNextFrame, itemPx, itemPy), 140u, 140u, 140u, 255u, 1u));

        // (e) Zero marker drawing when sceneMode != Mission (Bunker, Start, Unknown) OR on plain EndScene fallback!
        const SceneMode nonMissionModes[3] = {SceneMode::Bunker, SceneMode::Start, SceneMode::Unknown};
        for (SceneMode nm : nonMissionModes) {
            std::vector<uint8_t> imgNonMission;
            const uint64_t overlayPreNm = backend->GetStats().lootOverlayPassesRendered;
            renderLootFrame(nm, false, false, false, false, true, kTwoMarkers, 2u, false, imgNonMission);
            EXPECT(backend->GetStats().lootOverlayPassesRendered == overlayPreNm);
            EXPECT(PixelNear(pxAt(imgNonMission, cratePx, cratePy), 140u, 140u, 140u, 255u, 1u));
            EXPECT(PixelNear(pxAt(imgNonMission, itemPx, itemPy), 140u, 140u, 140u, 255u, 1u));
        }

        // Plain EndScene without WorldEnd must NEVER render loot overlay!
        {
            std::vector<uint8_t> imgPlainEndScene;
            const uint64_t overlayPrePlain = backend->GetStats().lootOverlayPassesRendered;
            renderLootFrame(SceneMode::Mission, false, false, false, false, false, kTwoMarkers, 2u, false, imgPlainEndScene);
            EXPECT(backend->GetStats().lootOverlayPassesRendered == overlayPrePlain);
            EXPECT(PixelNear(pxAt(imgPlainEndScene, cratePx, cratePy), 140u, 140u, 140u, 255u, 1u));
            EXPECT(PixelNear(pxAt(imgPlainEndScene, itemPx, itemPy), 140u, 140u, 140u, 255u, 1u));
        }

        // (f) Zero D3D11 state leakage into subsequent depth-tested 3D + 2D draws on the following frame.
        {
            // Render a loot overlay frame first, then immediately render a depth-tested occlusion frame.
            std::vector<uint8_t> tmp;
            renderLootFrame(SceneMode::Mission, true, true, false, false, true, kTwoMarkers, 2u, false, tmp);

            // Next frame: near green quad at y = -1.0, far red quad at y = +2.0 (must stay Z-occluded!).
            const PosDiffVert nearGreen[6] = {
                {-2.0f, -1.0f, -2.0f, 0xFF00C800u},
                {-2.0f, -1.0f,  2.0f, 0xFF00C800u},
                { 2.0f, -1.0f,  2.0f, 0xFF00C800u},
                {-2.0f, -1.0f, -2.0f, 0xFF00C800u},
                { 2.0f, -1.0f,  2.0f, 0xFF00C800u},
                { 2.0f, -1.0f, -2.0f, 0xFF00C800u},
            };
            const PosDiffVert farRed[6] = {
                {-2.0f,  2.0f, -2.0f, 0xFFC80000u},
                {-2.0f,  2.0f,  2.0f, 0xFFC80000u},
                { 2.0f,  2.0f,  2.0f, 0xFFC80000u},
                {-2.0f,  2.0f, -2.0f, 0xFFC80000u},
                { 2.0f,  2.0f,  2.0f, 0xFFC80000u},
                { 2.0f,  2.0f, -2.0f, 0xFFC80000u},
            };

            GraphicsConfig gc{};
            backend->SetGraphicsConfigOverride(true, gc);
            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &missionView);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &missionProj);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);

            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(nearGreen), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(farRed), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->EndScene() == kD3D_OK);

            std::vector<uint8_t> postStateImg;
            uint32_t rw = 0u, rh = 0u;
            EXPECT(readbackSurf(mainRt, postStateImg, rw, rh));
            const uint8_t* centerPx = pxAt(postStateImg, kW / 2u, kH / 2u);
            EXPECT(centerPx[0] == 0u && centerPx[1] == 200u && centerPx[2] == 0u);
        }

        backend->SetShadowsConfigOverride(false, ShadowsConfig{});
        backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
    }

    if (devIface) devIface->Release();
    if (minimapZ) minimapZ->Release();
    if (minimapRtt) minimapRtt->Release();
    if (mainZ) mainZ->Release();
    if (mainRt) mainRt->Release();
    if (d3d) d3d->Release();
    if (backend) {
        backend->Shutdown();
        EXPECT(backend->GetLastShutdownDeviceRefCount() == 0u);
    }
    dd->Release();
    ResetBridgeState();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

void TestStage4ForcedDepthSrvFailureWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    ResetBridgeState();
    const int64_t baselineSurf = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    IDirectDraw7* dd = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd) return;

    Dx7DirectDraw* ddImpl = static_cast<Dx7DirectDraw*>(dd);
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);
    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
    EXPECT(backend != nullptr && backend->IsInitialized());

    auto createSurf = [&](uint32_t w, uint32_t h, DWORD caps, PixelFormat fmt) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 d{};
        d.dwSize = sizeof(d);
        d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        d.dwWidth = w;
        d.dwHeight = h;
        d.ddsCaps.dwCaps = caps;
        d.ddpfPixelFormat = MakePixelFormat(fmt);
        IDirectDrawSurface7* s = nullptr;
        EXPECT(dd->CreateSurface(&d, &s, nullptr) == kDD_OK);
        return s;
    };

    constexpr uint32_t kW = 192u;
    constexpr uint32_t kH = 192u;
    IDirectDrawSurface7* mainRt = createSurf(kW, kH, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainZ = createSurf(kW, kH, kDDSCAPS_ZBUFFER, PixelFormat::Z24X8);
    EXPECT(mainRt && mainZ);
    EXPECT(mainRt->AddAttachedSurface(mainZ) == kDD_OK);

    // Force depth SRV creation failure before device creation allocates main Z-buffer DSV.
    if (backend) {
        backend->SetForceDepthSrvFailureForTest(true);
    }

    IDirect3D7* d3d = nullptr;
    EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);
    IDirect3DDevice7* devIface = nullptr;
    EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRt, &devIface) == kD3D_OK);

    if (devIface && backend && mainRt && mainZ) {
        Dx7Surface* mainZImpl = Dx7Surface::FromInterface(mainZ);
        EXPECT(mainZImpl != nullptr);
        if (mainZImpl) {
            ID3D11DepthStencilView* const initialDsv = mainZImpl->GetGpuDsv();
            EXPECT(initialDsv != nullptr);
            EXPECT(mainZImpl->GetGpuSrv() == nullptr);
            EXPECT(mainZImpl->GpuCacheRef().depthSrvUnavailable);

            // Re-requesting shader-readable DSV or depth SRV MUST keep the exact live fallback DSV
            // alive without calling ReleaseAll() mid-frame.
            EXPECT(backend->EnsureSurfaceDsv(mainZImpl, /*shaderReadable=*/true) == initialDsv);
            EXPECT(backend->EnsureSurfaceDepthSrv(mainZImpl) == nullptr);
            EXPECT(mainZImpl->GetGpuDsv() == initialDsv);

            ShadowsConfig sc{};
            sc.enabled = false;
            backend->SetShadowsConfigOverride(true, sc);

            GraphicsConfig gc{};
            gc.ssao = true;
            gc.ssaoStrength = 0.65f;
            gc.fxaa = true;
            gc.dynamicLights = true;
            gc.dynamicLightIntensity = 1.0f;
            gc.adaptiveFog = false;
            backend->SetGraphicsConfigOverride(true, gc);

            struct PosDiffVert {
                float x, y, z;
                DWORD diffuse;
            };
            struct GuiVert {
                float sx, sy, sz, rhw;
                DWORD diffuse;
            };
            constexpr DWORD kPosDiffFvf = kD3DFVF_XYZ | kD3DFVF_DIFFUSE;
            constexpr DWORD kGuiFvf = kD3DFVF_XYZRHW | kD3DFVF_DIFFUSE;

            D3DMATRIX idMat = MakeIdentityD3DMatrix();
            D3DMATRIX view = MakeIdentityD3DMatrix();
            view.m[0][0] = 1.0f; view.m[0][1] = 0.0f; view.m[0][2] = 0.0f; view.m[0][3] = 0.0f;
            view.m[1][0] = 0.0f; view.m[1][1] = 0.0f; view.m[1][2] = 1.0f; view.m[1][3] = 0.0f;
            view.m[2][0] = 0.0f; view.m[2][1] = 1.0f; view.m[2][2] = 0.0f; view.m[2][3] = 0.0f;
            view.m[3][0] = 0.0f; view.m[3][1] = 0.0f; view.m[3][2] = 5.0f; view.m[3][3] = 1.0f;

            D3DMATRIX proj{};
            const float zNear = 1.0f;
            const float zFar = 100.0f;
            proj.m[0][0] = 1.0f;
            proj.m[1][1] = 1.0f;
            proj.m[2][2] = zFar / (zFar - zNear);
            proj.m[2][3] = 1.0f;
            proj.m[3][2] = (-zNear * zFar) / (zFar - zNear);

            // Pre-WorldGeometryEnd opaque neutral gray blocker quad at y = 0.0 (depth mid).
            const PosDiffVert blockerGray[6] = {
                {-3.5f, 0.0f, -3.5f, 0xFFB4B4B4u},
                {-3.5f, 0.0f,  3.5f, 0xFFB4B4B4u},
                { 3.5f, 0.0f,  3.5f, 0xFFB4B4B4u},
                {-3.5f, 0.0f, -3.5f, 0xFFB4B4B4u},
                { 3.5f, 0.0f,  3.5f, 0xFFB4B4B4u},
                { 3.5f, 0.0f, -3.5f, 0xFFB4B4B4u},
            };

            // Post-WorldGeometryEnd far red quad at y = +2.0 (behind blocker -> MUST remain Z-occluded!).
            const PosDiffVert postFarRed[6] = {
                {-2.5f, 2.0f, -2.5f, 0xFFFF0000u},
                {-2.5f, 2.0f,  2.5f, 0xFFFF0000u},
                { 2.5f, 2.0f,  2.5f, 0xFFFF0000u},
                {-2.5f, 2.0f, -2.5f, 0xFFFF0000u},
                { 2.5f, 2.0f,  2.5f, 0xFFFF0000u},
                { 2.5f, 2.0f, -2.5f, 0xFFFF0000u},
            };

            // Post-WorldGeometryEnd near green quad at y = -1.5 (in front of blocker on right half -> MUST render!).
            const PosDiffVert postNearGreen[6] = {
                { 0.5f, -1.5f, -1.5f, 0xFF00DC00u},
                { 0.5f, -1.5f,  1.5f, 0xFF00DC00u},
                { 2.5f, -1.5f,  1.5f, 0xFF00DC00u},
                { 0.5f, -1.5f, -1.5f, 0xFF00DC00u},
                { 2.5f, -1.5f,  1.5f, 0xFF00DC00u},
                { 2.5f, -1.5f, -1.5f, 0xFF00DC00u},
            };

            // Post-WorldEnd 2D cyan HUD quad in top-left [8..28, 8..28].
            const GuiVert hudCyan[6] = {
                { 7.5f,  7.5f, 0.1f, 1.0f, 0xFF00FFFFu},
                {27.5f,  7.5f, 0.1f, 1.0f, 0xFF00FFFFu},
                {27.5f, 27.5f, 0.1f, 1.0f, 0xFF00FFFFu},
                { 7.5f,  7.5f, 0.1f, 1.0f, 0xFF00FFFFu},
                {27.5f, 27.5f, 0.1f, 1.0f, 0xFF00FFFFu},
                { 7.5f, 27.5f, 0.1f, 1.0f, 0xFF00FFFFu},
            };

            const uint64_t ssaoPre = backend->GetStats().ssaoPassesRendered;
            const uint64_t fxaaPre = backend->GetStats().fxaaPassesRendered;

            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &view);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj);
            devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(blockerGray), 6u, 0u) == kD3D_OK);

            // WorldGeometryEnd attempts SSAO -> EnsureSurfaceDepthSrv returns nullptr without touching initialDsv!
            MarkBridgeWorldGeometryEnd();

            // Subsequent depth-tested 3D draws use the exact live fallback DSV and preserved pre-boundary depth!
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(postFarRed), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kPosDiffFvf, const_cast<PosDiffVert*>(postNearGreen), 6u, 0u) == kD3D_OK);

            MarkBridgeWorldEnd();
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(hudCyan), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->EndScene() == kD3D_OK);

            // DSV pointer MUST be unchanged across the entire frame, SSAO cleanly skipped, FXAA ran.
            EXPECT(mainZImpl->GetGpuDsv() == initialDsv);
            EXPECT(mainZImpl->GetGpuSrv() == nullptr);
            EXPECT(backend->GetStats().ssaoPassesRendered == ssaoPre);
            EXPECT(backend->GetStats().fxaaPassesRendered == fxaaPre + 1u);

            std::vector<uint8_t> img;
            uint32_t rw = 0u, rh = 0u;
            Dx7Surface* mainRtImpl = Dx7Surface::FromInterface(mainRt);
            EXPECT(mainRtImpl && mainRtImpl->GetGpuTexture() &&
                   backend->ReadbackTexture2D(mainRtImpl->GetGpuTexture(), 0u, img, rw, rh));
            if (rw == kW && rh == kH) {
                auto pxAt = [&](uint32_t x, uint32_t y) -> const uint8_t* {
                    return &img[(y * kW + x) * 4u];
                };
                // Left-of-center (x=76, y=96): blocker + postFarRed overlap -> MUST remain gray (180,180,180), NOT red!
                const uint8_t* occludedPx = pxAt(76u, 96u);
                EXPECT(PixelNear(occludedPx, 180u, 180u, 180u, 255u, 3u));

                // Right-of-center (x=132, y=96): postNearGreen in front of blocker -> MUST render bright green (0,220,0)!
                const uint8_t* frontPx = pxAt(132u, 96u);
                EXPECT(frontPx[0] <= 3u && frontPx[1] >= 215u && frontPx[2] <= 3u);

                // Post-WorldEnd HUD (x=16, y=16): exact crisp cyan (0, 255, 255).
                const uint8_t* hudPx = pxAt(16u, 16u);
                EXPECT(hudPx[0] == 0u && hudPx[1] == 255u && hudPx[2] == 255u);
            }

            // Clearing forced failure + releasing GPU resources allows clean recovery to shader-readable R32_TYPELESS.
            backend->SetForceDepthSrvFailureForTest(false);
            mainZImpl->ReleaseGpuResources();
            EXPECT(!mainZImpl->GpuCacheRef().depthSrvUnavailable);
            ID3D11DepthStencilView* recoveredDsv = backend->EnsureSurfaceDsv(mainZImpl, /*shaderReadable=*/true);
            EXPECT(recoveredDsv != nullptr);
            EXPECT(mainZImpl->GetGpuSrv() != nullptr);
            EXPECT(!mainZImpl->GpuCacheRef().depthSrvUnavailable);

            backend->SetShadowsConfigOverride(false, ShadowsConfig{});
            backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
        }
    }

    if (devIface) devIface->Release();
    if (mainZ) mainZ->Release();
    if (mainRt) mainRt->Release();
    if (d3d) d3d->Release();
    if (backend) {
        backend->Shutdown();
        EXPECT(backend->GetLastShutdownDeviceRefCount() == 0u);
    }
    dd->Release();
    ResetBridgeState();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

void TestStage4FullIntegrationWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    // Combined Stage 4 end-to-end Mission WARP integration frame exercising ALL Stage 4 systems
    // simultaneously: CSM ShadowMap + DynamicLights + AdaptiveFog + SSAO + FXAA + Loot Overlay
    // (crate + item) + post-WorldEnd 2D HUD, plus FXAA -> markers -> HUD ordering and zero state leaks.
    ResetBridgeState();
    const int64_t baselineSurf = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    IDirectDraw7* dd = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
    if (!dd) return;

    Dx7DirectDraw* ddImpl = static_cast<Dx7DirectDraw*>(dd);
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);
    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
    EXPECT(backend != nullptr && backend->IsInitialized());
    EXPECT(backend != nullptr && backend->AreShadowShadersReady());
    EXPECT(backend != nullptr && backend->ArePostProcessShadersReady());
    EXPECT(backend != nullptr && backend->AreLootOverlayShadersReady());

    auto createSurf = [&](uint32_t w, uint32_t h, DWORD caps, PixelFormat fmt) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 d{};
        d.dwSize = sizeof(d);
        d.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        d.dwWidth = w;
        d.dwHeight = h;
        d.ddsCaps.dwCaps = caps;
        d.ddpfPixelFormat = MakePixelFormat(fmt);
        IDirectDrawSurface7* s = nullptr;
        EXPECT(dd->CreateSurface(&d, &s, nullptr) == kDD_OK);
        return s;
    };

    auto readbackSurf = [&](IDirectDrawSurface7* surf, std::vector<uint8_t>& outRgba, uint32_t& outW, uint32_t& outH) -> bool {
        Dx7Surface* impl = Dx7Surface::FromInterface(surf);
        if (!impl || !impl->GetGpuTexture()) return false;
        return backend->ReadbackTexture2D(impl->GetGpuTexture(), 0u, outRgba, outW, outH);
    };

    constexpr uint32_t kW = 192u;
    constexpr uint32_t kH = 192u;
    IDirectDrawSurface7* mainRt = createSurf(kW, kH, kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE, PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainZ = createSurf(kW, kH, kDDSCAPS_ZBUFFER, PixelFormat::Z24X8);
    EXPECT(mainRt && mainZ);
    EXPECT(mainRt->AddAttachedSurface(mainZ) == kDD_OK);

    IDirect3D7* d3d = nullptr;
    EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);
    IDirect3DDevice7* devIface = nullptr;
    EXPECT(d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRt, &devIface) == kD3D_OK);

    if (devIface && backend && mainRt && mainZ) {
        Dx7Direct3DDevice* devImpl = Dx7Direct3DDevice::FromInterface(devIface);
        EXPECT(devImpl != nullptr);

        struct WorldVert {
            float x, y, z;
            float nx, ny, nz;
            DWORD diffuse;
        };
        struct GuiVert {
            float sx, sy, sz, rhw;
            DWORD diffuse;
        };
        constexpr DWORD kWorldFvf = kD3DFVF_XYZ | kD3DFVF_NORMAL | kD3DFVF_DIFFUSE;
        constexpr DWORD kGuiFvf = kD3DFVF_XYZRHW | kD3DFVF_DIFFUSE;

        // Camera at (0, -5, 100) looking along +Y with +Z up, +X right so invView.m[3][2] == 100.0f
        // actively engages Mission AdaptiveFog while keeping clean perspective geometry!
        constexpr float kBaseZ = 100.0f;
        D3DMATRIX idMat = MakeIdentityD3DMatrix();
        D3DMATRIX view = MakeIdentityD3DMatrix();
        view.m[0][0] = 1.0f; view.m[0][1] = 0.0f; view.m[0][2] = 0.0f; view.m[0][3] = 0.0f;
        view.m[1][0] = 0.0f; view.m[1][1] = 0.0f; view.m[1][2] = 1.0f; view.m[1][3] = 0.0f;
        view.m[2][0] = 0.0f; view.m[2][1] = 1.0f; view.m[2][2] = 0.0f; view.m[2][3] = 0.0f;
        view.m[3][0] = 0.0f; view.m[3][1] = -kBaseZ; view.m[3][2] = 5.0f; view.m[3][3] = 1.0f;

        D3DMATRIX proj{};
        const float zNear = 1.0f;
        const float zFar = 100.0f;
        proj.m[0][0] = 1.0f;
        proj.m[1][1] = 1.0f;
        proj.m[2][2] = zFar / (zFar - zNear);
        proj.m[2][3] = 1.0f;
        proj.m[3][2] = (-zNear * zFar) / (zFar - zNear);

        // 1. High-contrast white 3D diagonal triangle on the left (CSM caster + FXAA edge target).
        const WorldVert diagCasterTri[3] = {
            {-4.5f, 0.0f, kBaseZ - 3.0f, 0.0f, -1.0f, 0.0f, 0xFFFFFFFFu},
            {-1.5f, 0.0f, kBaseZ + 3.0f, 0.0f, -1.0f, 0.0f, 0xFFFFFFFFu},
            {-1.5f, 0.0f, kBaseZ - 3.0f, 0.0f, -1.0f, 0.0f, 0xFFFFFFFFu},
        };

        // 2. Dark 3D terrain receiver quad in the bottom-right (illuminated by DynamicLight + CSM + SSAO + AdaptiveFog).
        const WorldVert darkTerrainWall[6] = {
            { 0.0f, 2.0f, kBaseZ - 6.0f, 0.0f, -1.0f, 0.0f, 0xFF282828u},
            { 0.0f, 2.0f, kBaseZ - 1.5f, 0.0f, -1.0f, 0.0f, 0xFF282828u},
            { 6.0f, 2.0f, kBaseZ - 1.5f, 0.0f, -1.0f, 0.0f, 0xFF282828u},
            { 0.0f, 2.0f, kBaseZ - 6.0f, 0.0f, -1.0f, 0.0f, 0xFF282828u},
            { 6.0f, 2.0f, kBaseZ - 1.5f, 0.0f, -1.0f, 0.0f, 0xFF282828u},
            { 6.0f, 2.0f, kBaseZ - 6.0f, 0.0f, -1.0f, 0.0f, 0xFF282828u},
        };

        // 3. Crate & ground item markers in the clean upper-right mid-gray region (sy = 72).
        const BwDx7LootMarker kMarkers[2] = {
            {{0.4166667f, 0.0f, kBaseZ + 1.25f}, kLootMarkerKindCrate},
            {{2.9166667f, 0.0f, kBaseZ + 1.25f}, kLootMarkerKindItem},
        };
        const D3DVIEWPORT7 mainVp{0u, 0u, kW, kH, 0.0f, 1.0f};
        float crateSx = 0.0f, crateSy = 0.0f;
        float itemSx = 0.0f, itemSy = 0.0f;
        EXPECT(ProjectLootMarkerToScreen(kMarkers[0].pos, view, proj, mainVp, crateSx, crateSy));
        EXPECT(ProjectLootMarkerToScreen(kMarkers[1].pos, view, proj, mainVp, itemSx, itemSy));
        const uint32_t cratePx = static_cast<uint32_t>(std::floor(crateSx));
        const uint32_t cratePy = static_cast<uint32_t>(std::floor(crateSy));
        const uint32_t itemPx = static_cast<uint32_t>(std::floor(itemSx));
        const uint32_t itemPy = static_cast<uint32_t>(std::floor(itemSy));
        EXPECT(cratePx == 104u && cratePy == 72u);
        EXPECT(itemPx == 152u && itemPy == 72u);

        // 4. Post-WorldEnd 2D HUD: magenta quad covering right half of crate [106..123, 62..81]
        //    + 1px crisp vertical white HUD line at x = 6, y in [20..120].
        const GuiVert hudPrimitives[12] = {
            // Magenta HUD quad overlapping right half of crate marker
            {105.5f, 61.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {123.5f, 61.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {123.5f, 81.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {105.5f, 61.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {123.5f, 81.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {105.5f, 81.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            // 1px crisp white HUD line at x = 6 (covers pixel x=6 via +0.5 D3D7 offset)
            {  5.5f, 19.5f, 0.1f, 1.0f, 0xFFFFFFFFu},
            {  6.5f, 19.5f, 0.1f, 1.0f, 0xFFFFFFFFu},
            {  6.5f, 120.5f, 0.1f, 1.0f, 0xFFFFFFFFu},
            {  5.5f, 19.5f, 0.1f, 1.0f, 0xFFFFFFFFu},
            {  6.5f, 120.5f, 0.1f, 1.0f, 0xFFFFFFFFu},
            {  5.5f, 120.5f, 0.1f, 1.0f, 0xFFFFFFFFu},
        };

        const DWORD rawFogDensityBits = FloatToDwordBits(0.004f);

        auto pxAt = [&](const std::vector<uint8_t>& img, uint32_t x, uint32_t y) -> const uint8_t* {
            return &img[(y * kW + x) * 4u];
        };

        auto renderCombinedMissionFrame = [&](bool fxaaOn, std::vector<uint8_t>& outRgba) {
            ShadowsConfig sc{};
            sc.enabled = true;
            sc.resolution = 512u;
            backend->SetShadowsConfigOverride(true, sc);

            GraphicsConfig gc{};
            gc.ssao = true;
            gc.ssaoStrength = 0.55f;
            gc.fxaa = fxaaOn;
            gc.dynamicLights = true;
            gc.dynamicLightIntensity = 1.25f;
            gc.adaptiveFog = true;
            backend->SetGraphicsConfigOverride(true, gc);

            D3DLIGHT7 sun{};
            sun.dltType = kD3DLIGHT_DIRECTIONAL;
            sun.dcvDiffuse = {1.0f, 1.0f, 1.0f, 1.0f};
            sun.dcvAmbient = {0.3f, 0.3f, 0.3f, 1.0f};
            sun.dvDirection = {0.2f, 0.5f, -0.8f};
            EXPECT(devIface->SetLight(0u, &sun) == kD3D_OK);
            EXPECT(devIface->LightEnable(0u, TRUE) == kD3D_OK);

            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
            SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &view);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj);
            devIface->SetViewport(const_cast<D3DVIEWPORT7*>(&mainVp));
            devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGVERTEXMODE, kD3DFOG_EXP2);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGTABLEMODE, kD3DFOG_NONE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGCOLOR, 0xFF8C8C8Cu);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGDENSITY, rawFogDensityBits);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF8C8C8Cu, 1.0f, 0u) == kD3D_OK);

            // Opaque caster triangle (Default pass).
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kWorldFvf, const_cast<WorldVert*>(diagCasterTri), 3u, 0u) == kD3D_OK);

            // Dark terrain receiver (LandscapeTerrain pass).
            SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kWorldFvf, const_cast<WorldVert*>(darkTerrainWall), 6u, 0u) == kD3D_OK);
            SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));

            // Submit warm dynamic point light in front of dark terrain wall + loot markers.
            BwDx7DynamicLight warmLight{};
            warmLight.type = kDynamicLightTypePoint;
            warmLight.sourceId = 4201u;
            warmLight.pos[0] = 3.0f;
            warmLight.pos[1] = 0.5f;
            warmLight.pos[2] = kBaseZ - 3.75f;
            warmLight.radius = 8.0f;
            warmLight.color[0] = 1.0f;
            warmLight.color[1] = 0.55f;
            warmLight.color[2] = 0.15f;
            warmLight.intensity = 1.6f;
            SubmitBridgeLight(&warmLight);
            SubmitBridgeLootMarkers(kMarkers, 2u);

            // WorldGeometryEnd -> SSAO; WorldEnd -> FXAA -> Loot Overlay.
            MarkBridgeWorldGeometryEnd();
            MarkBridgeWorldEnd();

            // Post-WorldEnd 2D HUD (must draw crisp over markers and unblurred by FXAA).
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(hudPrimitives), 12u, 0u) == kD3D_OK);
            EXPECT(devIface->EndScene() == kD3D_OK);

            // AdaptiveFog must never mutate the FFP FOGDENSITY render state.
            DWORD storedFogBits = 0u;
            EXPECT(devIface->GetRenderState(kD3DRENDERSTATE_FOGDENSITY, &storedFogBits) == kD3D_OK);
            EXPECT(storedFogBits == rawFogDensityBits);

            EXPECT(devIface->LightEnable(0u, FALSE) == kD3D_OK);

            uint32_t rw = 0u, rh = 0u;
            EXPECT(readbackSurf(mainRt, outRgba, rw, rh));
            EXPECT(rw == kW && rh == kH);
        };

        // Render FXAA=0 reference frame, then full ALL-ON (FXAA=1) frame.
        std::vector<uint8_t> imgNoFxaa, imgAllOn;
        renderCombinedMissionFrame(false, imgNoFxaa);

        const D3D11SurfaceSyncStats statsPre = backend->GetStats();
        renderCombinedMissionFrame(true, imgAllOn);
        const D3D11SurfaceSyncStats statsPost = backend->GetStats();

        // 1. Verify EVERY Stage 4 subsystem executed in the single combined frame!
        EXPECT(statsPost.csmPassesRendered == statsPre.csmPassesRendered + kCsmCascadeCount);
        EXPECT(statsPost.csmCasterDraws >= statsPre.csmCasterDraws + kCsmCascadeCount);
        EXPECT(devImpl != nullptr && devImpl->GetLastFlushedDynamicLightCount() == 1u);
        EXPECT(statsPost.ssaoPassesRendered == statsPre.ssaoPassesRendered + 1u);
        EXPECT(statsPost.fxaaPassesRendered == statsPre.fxaaPassesRendered + 1u);
        EXPECT(statsPost.lootOverlayPassesRendered == statsPre.lootOverlayPassesRendered + 1u);
        EXPECT(statsPost.lootMarkersRendered == statsPre.lootMarkersRendered + 2u);

        // 2. Verify DynamicLight warmly illuminated the dark terrain wall (x=136, y=148).
        const uint8_t* litWallPx = pxAt(imgAllOn, 136u, 148u);
        EXPECT(litWallPx[0] > 70u && litWallPx[0] > litWallPx[2] + 20u);

        // 3. Verify FXAA actually smoothed the 3D diagonal triangle edge on the left.
        auto countTriAntiAliased = [&](const std::vector<uint8_t>& img) -> uint32_t {
            uint32_t count = 0u;
            for (uint32_t y = 30u; y <= 160u; ++y) {
                for (uint32_t x = 10u; x <= 70u; ++x) {
                    const uint8_t r = pxAt(img, x, y)[0];
                    if (r > 145u && r < 250u) {
                        ++count;
                    }
                }
            }
            return count;
        };
        EXPECT(countTriAntiAliased(imgNoFxaa) == 0u);
        EXPECT(countTriAntiAliased(imgAllOn) >= 20u);

        // 4. Verify FXAA -> Loot Overlay ordering: item marker & unoccluded left half of crate are
        //    BIT-FOR-BIT identical between FXAA=0 and FXAA=1 (zero FXAA blur on loot markers!).
        const uint8_t* crateCenter = pxAt(imgAllOn, cratePx, cratePy);
        const uint8_t* itemCenter = pxAt(imgAllOn, itemPx, itemPy);
        EXPECT(crateCenter[0] > 235u && crateCenter[1] >= 195u && crateCenter[1] <= 220u && crateCenter[2] < 90u);
        EXPECT(itemCenter[0] < 100u && itemCenter[1] > 225u && itemCenter[2] > 200u);

        const uint8_t* crateBracket = pxAt(imgAllOn, cratePx - 10u, cratePy - 10u);
        EXPECT(crateBracket[0] > 225u && crateBracket[1] >= 185u && crateBracket[2] < 100u);

        bool itemExactAfterFxaa = true;
        for (uint32_t y = itemPy - 14u; y <= itemPy + 14u && itemExactAfterFxaa; ++y) {
            for (uint32_t x = itemPx - 14u; x <= itemPx + 14u; ++x) {
                const uint8_t* a = pxAt(imgNoFxaa, x, y);
                const uint8_t* b = pxAt(imgAllOn, x, y);
                if (a[0] != b[0] || a[1] != b[1] || a[2] != b[2]) {
                    itemExactAfterFxaa = false;
                    break;
                }
            }
        }
        EXPECT(itemExactAfterFxaa);

        bool crateLeftExactAfterFxaa = true;
        for (uint32_t y = cratePy - 13u; y <= cratePy + 13u && crateLeftExactAfterFxaa; ++y) {
            for (uint32_t x = cratePx - 13u; x <= cratePx; ++x) {
                const uint8_t* a = pxAt(imgNoFxaa, x, y);
                const uint8_t* b = pxAt(imgAllOn, x, y);
                if (a[0] != b[0] || a[1] != b[1] || a[2] != b[2]) {
                    crateLeftExactAfterFxaa = false;
                    break;
                }
            }
        }
        EXPECT(crateLeftExactAfterFxaa);

        // 5. Verify Loot Overlay -> HUD ordering: magenta HUD quad cleanly overwrites right half
        //    of crate marker, and 1px vertical white HUD line stays 100% crisp & unblurred.
        bool hudOverwroteCrate = true;
        for (uint32_t y = 63u; y <= 80u && hudOverwroteCrate; ++y) {
            for (uint32_t x = 107u; x <= 122u; ++x) {
                const uint8_t* p = pxAt(imgAllOn, x, y);
                if (p[0] != 255u || p[1] != 0u || p[2] != 255u) {
                    hudOverwroteCrate = false;
                    break;
                }
            }
        }
        EXPECT(hudOverwroteCrate);

        for (uint32_t y = 25u; y <= 115u; y += 15u) {
            const uint8_t* pL = pxAt(imgAllOn, 5u, y);
            const uint8_t* pC = pxAt(imgAllOn, 6u, y);
            const uint8_t* pR = pxAt(imgAllOn, 7u, y);
            EXPECT(PixelNear(pL, 140u, 140u, 140u, 255u, 1u));
            EXPECT(pC[0] == 255u && pC[1] == 255u && pC[2] == 255u);
            EXPECT(PixelNear(pR, 140u, 140u, 140u, 255u, 1u));
        }

        // 6. Verify zero D3D11 state leaks into a subsequent depth-tested 3D occlusion frame.
        {
            const WorldVert nearGreen[6] = {
                {-2.0f, -1.0f, kBaseZ - 2.0f, 0.0f, -1.0f, 0.0f, 0xFF00C800u},
                {-2.0f, -1.0f, kBaseZ + 2.0f, 0.0f, -1.0f, 0.0f, 0xFF00C800u},
                { 2.0f, -1.0f, kBaseZ + 2.0f, 0.0f, -1.0f, 0.0f, 0xFF00C800u},
                {-2.0f, -1.0f, kBaseZ - 2.0f, 0.0f, -1.0f, 0.0f, 0xFF00C800u},
                { 2.0f, -1.0f, kBaseZ + 2.0f, 0.0f, -1.0f, 0.0f, 0xFF00C800u},
                { 2.0f, -1.0f, kBaseZ - 2.0f, 0.0f, -1.0f, 0.0f, 0xFF00C800u},
            };
            const WorldVert farRed[6] = {
                {-2.0f,  2.0f, kBaseZ - 2.0f, 0.0f, -1.0f, 0.0f, 0xFFC80000u},
                {-2.0f,  2.0f, kBaseZ + 2.0f, 0.0f, -1.0f, 0.0f, 0xFFC80000u},
                { 2.0f,  2.0f, kBaseZ + 2.0f, 0.0f, -1.0f, 0.0f, 0xFFC80000u},
                {-2.0f,  2.0f, kBaseZ - 2.0f, 0.0f, -1.0f, 0.0f, 0xFFC80000u},
                { 2.0f,  2.0f, kBaseZ + 2.0f, 0.0f, -1.0f, 0.0f, 0xFFC80000u},
                { 2.0f,  2.0f, kBaseZ - 2.0f, 0.0f, -1.0f, 0.0f, 0xFFC80000u},
            };

            ShadowsConfig scOff{};
            scOff.enabled = false;
            backend->SetShadowsConfigOverride(true, scOff);
            GraphicsConfig gcOff{};
            backend->SetGraphicsConfigOverride(true, gcOff);

            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &view);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);

            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kWorldFvf, const_cast<WorldVert*>(nearGreen), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kWorldFvf, const_cast<WorldVert*>(farRed), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->EndScene() == kD3D_OK);

            std::vector<uint8_t> followImg;
            uint32_t rw = 0u, rh = 0u;
            EXPECT(readbackSurf(mainRt, followImg, rw, rh));
            const uint8_t* centerPx = pxAt(followImg, kW / 2u, kH / 2u);
            EXPECT(centerPx[0] == 0u && centerPx[1] == 200u && centerPx[2] == 0u);
        }

        backend->SetShadowsConfigOverride(false, ShadowsConfig{});
        backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
    }

    if (devIface) devIface->Release();
    if (mainZ) mainZ->Release();
    if (mainRt) mainRt->Release();
    if (d3d) d3d->Release();
    if (backend) {
        backend->Shutdown();
        EXPECT(backend->GetLastShutdownDeviceRefCount() == 0u);
    }
    dd->Release();
    ResetBridgeState();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

#ifdef BW_ENABLE_CAPTURE_AB
void TestCaptureConfigIniParsingAndClamping() {
    using namespace bw::dx7;

    // 1. Defaults when [Capture] is absent.
    const Dx7Config defCfg = ParseDx7ConfigText("[Renderer]\nAnisotropy=16\n");
    EXPECT(!defCfg.capture.enabled);
    EXPECT(defCfg.capture.outputDir == L"captures");
    EXPECT(defCfg.capture.ffmpegPath == L"ffmpeg.exe");
    EXPECT(defCfg.capture.toggleVanillaKey == 120);
    EXPECT(defCfg.capture.screenshotKey == 121);
    EXPECT(defCfg.capture.videoKey == 122);
    EXPECT(defCfg.capture.videoHeight == 1440);
    EXPECT(defCfg.capture.videoFps == 60);
    EXPECT(!ContainsEmDash(FormatDx7ConfigSummary(defCfg)));

    // 2. Explicit valid values.
    const std::string customIni =
        "[Capture]\n"
        "Enabled=1\n"
        "OutputDir=my_shots\\ab\n"
        "FfmpegPath=\"C:\\Tools\\ffmpeg\\bin\\ffmpeg.exe\"\n"
        "ToggleVanillaKey=119\n"
        "ScreenshotKey=123\n"
        "VideoKey=118\n"
        "VideoHeight=1080\n"
        "VideoFps=30\n";
    const Dx7Config customCfg = ParseDx7ConfigText(customIni);
    EXPECT(customCfg.capture.enabled);
    EXPECT(customCfg.capture.outputDir == L"my_shots\\ab");
    EXPECT(customCfg.capture.ffmpegPath == L"C:\\Tools\\ffmpeg\\bin\\ffmpeg.exe");
    EXPECT(customCfg.capture.toggleVanillaKey == 119);
    EXPECT(customCfg.capture.screenshotKey == 123);
    EXPECT(customCfg.capture.videoKey == 118);
    EXPECT(customCfg.capture.videoHeight == 1080);
    EXPECT(customCfg.capture.videoFps == 30);

    // 3. Lower and upper clamping bounds.
    const std::string lowIni =
        "[Capture]\n"
        "Enabled=true\n"
        "ToggleVanillaKey=0\n"
        "ScreenshotKey=-10\n"
        "VideoKey=0\n"
        "VideoHeight=120\n"
        "VideoFps=5\n";
    const Dx7Config lowCfg = ParseDx7ConfigText(lowIni);
    EXPECT(lowCfg.capture.enabled);
    EXPECT(lowCfg.capture.toggleVanillaKey == 1);
    EXPECT(lowCfg.capture.screenshotKey == 1);
    EXPECT(lowCfg.capture.videoKey == 1);
    EXPECT(lowCfg.capture.videoHeight == 480);
    EXPECT(lowCfg.capture.videoFps == 15);

    const std::string highIni =
        "[Capture]\n"
        "ToggleVanillaKey=999\n"
        "ScreenshotKey=300\n"
        "VideoKey=512\n"
        "VideoHeight=4320\n"
        "VideoFps=240\n";
    const Dx7Config highCfg = ParseDx7ConfigText(highIni);
    EXPECT(highCfg.capture.toggleVanillaKey == 254);
    EXPECT(highCfg.capture.screenshotKey == 254);
    EXPECT(highCfg.capture.videoKey == 254);
    EXPECT(highCfg.capture.videoHeight == 2160);
    EXPECT(highCfg.capture.videoFps == 120);

    // 4. Relative vs absolute OutputDir resolution.
    const std::wstring relResolved = ResolveDx7CaptureOutputDir(customCfg.capture, L"C:\\GameDir");
    EXPECT(relResolved == L"C:\\GameDir\\my_shots\\ab");
    Dx7CaptureConfig absCfg{};
    absCfg.outputDir = L"D:\\AbsoluteShots";
    EXPECT(ResolveDx7CaptureOutputDir(absCfg, L"C:\\GameDir") == L"D:\\AbsoluteShots");
}

void TestCaptureWicPngRoundTrip() {
    using namespace bw::dx7;

    const std::filesystem::path tempDir = MakeUniqueTempDir(L"wic_png");
    const std::filesystem::path pngPath = tempDir / L"nested" / L"pattern_16x16.png";

    constexpr uint32_t kW = 16u;
    constexpr uint32_t kH = 16u;
    std::vector<uint8_t> srcRgba(static_cast<size_t>(kW) * kH * 4u);
    for (uint32_t y = 0u; y < kH; ++y) {
        for (uint32_t x = 0u; x < kW; ++x) {
            const size_t o = (static_cast<size_t>(y) * kW + x) * 4u;
            srcRgba[o + 0] = static_cast<uint8_t>(x * 17u);
            srcRgba[o + 1] = static_cast<uint8_t>(y * 17u);
            srcRgba[o + 2] = static_cast<uint8_t>((x ^ y) * 16u);
            srcRgba[o + 3] = ((x + y) % 3u == 0u) ? 255u : 180u;
        }
    }
    // Distinct primary color corner pixels to catch any R/B channel swap.
    srcRgba[0] = 250u; srcRgba[1] = 10u; srcRgba[2] = 20u; srcRgba[3] = 255u; // (0,0) red-dominant
    srcRgba[4] = 15u;  srcRgba[5] = 240u; srcRgba[6] = 25u; srcRgba[7] = 255u; // (1,0) green-dominant
    srcRgba[8] = 30u;  srcRgba[9] = 40u; srcRgba[10] = 245u; srcRgba[11] = 255u; // (2,0) blue-dominant

    EXPECT(WriteRgba8PngWic(pngPath.wstring(), srcRgba.data(), kW, kH));
    EXPECT(std::filesystem::exists(pngPath));

    // Verify 8-byte PNG signature header.
    {
        std::ifstream ifs(pngPath, std::ios::binary);
        uint8_t sig[8]{};
        ifs.read(reinterpret_cast<char*>(sig), sizeof(sig));
        EXPECT(ifs.gcount() == 8);
        static constexpr uint8_t kPngSig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
        EXPECT(std::memcmp(sig, kPngSig, 8) == 0);
    }

    // Decode via WIC and verify exact pixel values.
    std::vector<uint8_t> decodedRgba;
    uint32_t decW = 0u, decH = 0u;
    EXPECT(ReadPngToRgba8Wic(pngPath.wstring(), decodedRgba, decW, decH));
    EXPECT(decW == kW && decH == kH);
    EXPECT(decodedRgba.size() == srcRgba.size());
    if (decodedRgba.size() == srcRgba.size()) {
        EXPECT(std::memcmp(decodedRgba.data(), srcRgba.data(), srcRgba.size()) == 0);
    }

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

void TestCaptureDualPassWorldEndAndStatusDotWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    const int64_t baselineSurf = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();
    const std::filesystem::path tempDir = MakeUniqueTempDir(L"dual_pass_ab");

    ResetBridgeState();

    // Create hidden Win32 window for PresentSurface corner status dot verification.
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"BwDx7CaptureTestWnd";
    RegisterClassW(&wc);
    constexpr uint32_t kW = 192u;
    constexpr uint32_t kH = 192u;
    HWND hwnd = CreateWindowExW(
        0u,
        wc.lpszClassName,
        L"CaptureTest",
        WS_POPUP,
        0, 0, static_cast<int>(kW), static_cast<int>(kH),
        nullptr, nullptr, wc.hInstance, nullptr
    );
    EXPECT(hwnd != nullptr);

    IDirectDraw7* dd = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd);
    EXPECT(ddImpl != nullptr);
    if (!ddImpl || !hwnd) {
        if (dd) dd->Release();
        if (hwnd) DestroyWindow(hwnd);
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        return;
    }

    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);
    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
    EXPECT(backend != nullptr && backend->IsInitialized());
    if (backend) {
        EXPECT(backend->EnsureSwapChain(hwnd, kW, kH, false));
    }

    IDirect3D7* d3d = nullptr;
    EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

    DDSURFACEDESC2 rtDesc{};
    rtDesc.dwSize = sizeof(rtDesc);
    rtDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    rtDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY;
    rtDesc.dwWidth = kW;
    rtDesc.dwHeight = kH;
    rtDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);

    IDirectDrawSurface7* mainRtIface = nullptr;
    EXPECT(dd->CreateSurface(&rtDesc, &mainRtIface, nullptr) == kDD_OK);
    auto* mainRt = Dx7Surface::FromInterface(mainRtIface);

    DDSURFACEDESC2 zDesc{};
    zDesc.dwSize = sizeof(zDesc);
    zDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    zDesc.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY;
    zDesc.dwWidth = kW;
    zDesc.dwHeight = kH;
    zDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::Z24X8);

    IDirectDrawSurface7* mainZIface = nullptr;
    EXPECT(dd->CreateSurface(&zDesc, &mainZIface, nullptr) == kDD_OK);
    EXPECT(mainRtIface && mainZIface && mainRtIface->AddAttachedSurface(mainZIface) == kDD_OK);

    // Mipmapped 2-level texture to exercise AF=1x (Pass A) vs AF=16x (Pass B) sampler state selection.
    DDSURFACEDESC2 texDesc{};
    texDesc.dwSize = sizeof(texDesc);
    texDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT | kDDSD_MIPMAPCOUNT;
    texDesc.ddsCaps.dwCaps = kDDSCAPS_TEXTURE | kDDSCAPS_MIPMAP | kDDSCAPS_COMPLEX;
    texDesc.dwWidth = 8u;
    texDesc.dwHeight = 8u;
    texDesc.dwMipMapCount = 2u;
    texDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mipTexIface = nullptr;
    EXPECT(dd->CreateSurface(&texDesc, &mipTexIface, nullptr) == kDD_OK);
    if (mipTexIface) {
        DDSURFACEDESC2 lockDesc{};
        lockDesc.dwSize = sizeof(lockDesc);
        if (mipTexIface->Lock(nullptr, &lockDesc, kDDLOCK_WAIT, nullptr) == kDD_OK) {
            auto* dst = static_cast<uint8_t*>(lockDesc.lpSurface);
            for (uint32_t y = 0u; y < 8u; ++y) {
                auto* row = reinterpret_cast<uint32_t*>(dst + y * lockDesc.lPitch);
                for (uint32_t x = 0u; x < 8u; ++x) {
                    row[x] = ((x + y) & 1u) ? 0xFFC0C0C0u : 0xFF909090u;
                }
            }
            mipTexIface->Unlock(nullptr);
        }
    }

    IDirect3DDevice7* devIface = nullptr;
    EXPECT(d3d && mainRtIface && d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRtIface, &devIface) == kD3D_OK);
    auto* devImpl = Dx7Direct3DDevice::FromInterface(devIface);

    if (backend && devIface && devImpl && mainRt && mipTexIface) {
        struct WorldTexVert {
            float x, y, z;
            float nx, ny, nz;
            DWORD diffuse;
            float u, v;
        };
        struct GuiVert {
            float sx, sy, sz, rhw;
            DWORD diffuse;
        };
        constexpr DWORD kWorldTexFvf = kD3DFVF_XYZ | kD3DFVF_NORMAL | kD3DFVF_DIFFUSE | kD3DFVF_TEX1;
        constexpr DWORD kGuiFvf = kD3DFVF_XYZRHW | kD3DFVF_DIFFUSE;

        constexpr float kBaseZ = 100.0f;
        D3DMATRIX idMat = MakeIdentityD3DMatrix();
        D3DMATRIX view = MakeIdentityD3DMatrix();
        view.m[0][0] = 1.0f; view.m[0][1] = 0.0f; view.m[0][2] = 0.0f; view.m[0][3] = 0.0f;
        view.m[1][0] = 0.0f; view.m[1][1] = 0.0f; view.m[1][2] = 1.0f; view.m[1][3] = 0.0f;
        view.m[2][0] = 0.0f; view.m[2][1] = 1.0f; view.m[2][2] = 0.0f; view.m[2][3] = 0.0f;
        view.m[3][0] = 0.0f; view.m[3][1] = -kBaseZ; view.m[3][2] = 5.0f; view.m[3][3] = 1.0f;

        D3DMATRIX proj{};
        const float zNear = 1.0f;
        const float zFar = 100.0f;
        proj.m[0][0] = 1.0f;
        proj.m[1][1] = 1.0f;
        proj.m[2][2] = zFar / (zFar - zNear);
        proj.m[2][3] = 1.0f;
        proj.m[3][2] = (-zNear * zFar) / (zFar - zNear);

        const D3DVIEWPORT7 mainVp{0u, 0u, kW, kH, 0.0f, 1.0f};

        // High-contrast diagonal white 3D triangle on left (CSM caster + FXAA edge).
        const WorldTexVert diagCasterTri[3] = {
            {-4.5f, 0.0f, kBaseZ - 3.0f, 0.0f, -1.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
            {-1.5f, 0.0f, kBaseZ + 3.0f, 0.0f, -1.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
            {-1.5f, 0.0f, kBaseZ - 3.0f, 0.0f, -1.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
        };

        // Dark 3D terrain wall in bottom-right (illuminated by DynamicLight in Pass B, dark in Pass A).
        const WorldTexVert darkTerrainWall[6] = {
            { 0.0f, 2.0f, kBaseZ - 6.0f, 0.0f, -1.0f, 0.0f, 0xFF282828u, 0.0f, 0.0f},
            { 0.0f, 2.0f, kBaseZ - 1.5f, 0.0f, -1.0f, 0.0f, 0xFF282828u, 0.0f, 1.0f},
            { 6.0f, 2.0f, kBaseZ - 1.5f, 0.0f, -1.0f, 0.0f, 0xFF282828u, 1.0f, 1.0f},
            { 0.0f, 2.0f, kBaseZ - 6.0f, 0.0f, -1.0f, 0.0f, 0xFF282828u, 0.0f, 0.0f},
            { 6.0f, 2.0f, kBaseZ - 1.5f, 0.0f, -1.0f, 0.0f, 0xFF282828u, 1.0f, 1.0f},
            { 6.0f, 2.0f, kBaseZ - 6.0f, 0.0f, -1.0f, 0.0f, 0xFF282828u, 1.0f, 0.0f},
        };

        const BwDx7LootMarker kMarkers[1] = {
            {{0.4166667f, 0.0f, kBaseZ + 1.25f}, kLootMarkerKindCrate},
        };
        float crateSx = 0.0f, crateSy = 0.0f;
        EXPECT(ProjectLootMarkerToScreen(kMarkers[0].pos, view, proj, mainVp, crateSx, crateSy));
        const uint32_t cratePx = static_cast<uint32_t>(std::floor(crateSx));
        const uint32_t cratePy = static_cast<uint32_t>(std::floor(crateSy));

        // Selected tactical pause route segment + destination marker in empty upper-right region
        // (midpoint projects to (144, 48), clear of triangle, wall, crate, HUD quad, and status dot).
        const BwDx7PauseSegment kPauseSegs[1] = {
            {{1.5f, 0.0f, kBaseZ + 2.5f}, {3.5f, 0.0f, kBaseZ + 2.5f}, bw::dx7_bridge::kPauseSegmentFlagSelected},
        };
        const BwDx7PauseMarker kPauseMarkers[1] = {
            {{3.5f, 0.0f, kBaseZ + 2.5f}, bw::dx7_bridge::kPauseMarkerKindSelectedDest, 1.0f},
        };
        const uint32_t pauseMidPx = 144u;
        const uint32_t pauseMidPy = 48u;

        // Bright magenta post-WorldEnd 2D HUD quad [12..52, 12..52].
        const GuiVert hudQuad[6] = {
            {11.5f, 11.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {52.5f, 11.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {52.5f, 52.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {11.5f, 11.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {52.5f, 52.5f, 0.1f, 1.0f, 0xFFFF00FFu},
            {11.5f, 52.5f, 0.1f, 1.0f, 0xFFFF00FFu},
        };

        auto pxAt = [&](const std::vector<uint8_t>& img, uint32_t x, uint32_t y) -> const uint8_t* {
            return &img[(y * kW + x) * 4u];
        };

        auto countMagentaHudPixels = [&](const std::vector<uint8_t>& img) -> uint32_t {
            uint32_t count = 0u;
            for (uint32_t y = 0u; y < kH; ++y) {
                for (uint32_t x = 0u; x < kW; ++x) {
                    const uint8_t* p = pxAt(img, x, y);
                    if (p[0] > 240u && p[1] < 15u && p[2] > 240u) {
                        ++count;
                    }
                }
            }
            return count;
        };

        auto countTriAntiAliased = [&](const std::vector<uint8_t>& img) -> uint32_t {
            uint32_t count = 0u;
            for (uint32_t y = 60u; y <= 160u; ++y) {
                for (uint32_t x = 10u; x <= 70u; ++x) {
                    const uint8_t r = pxAt(img, x, y)[0];
                    if (r > 145u && r < 250u) {
                        ++count;
                    }
                }
            }
            return count;
        };

        ShadowsConfig sc{};
        sc.enabled = true;
        sc.resolution = 512u;
        backend->SetShadowsConfigOverride(true, sc);

        GraphicsConfig gc{};
        gc.ssao = true;
        gc.ssaoStrength = 0.55f;
        gc.fxaa = true;
        gc.dynamicLights = true;
        gc.dynamicLightIntensity = 1.25f;
        gc.adaptiveFog = true;
        backend->SetGraphicsConfigOverride(true, gc);

        Dx7CaptureConfig capCfg{};
        capCfg.enabled = true;
        capCfg.outputDir = tempDir.wstring();
        backend->SetCaptureConfigOverride(true, capCfg);

        auto renderMissionFrameWithHud = [&]() {
            D3DLIGHT7 sun{};
            sun.dltType = kD3DLIGHT_DIRECTIONAL;
            sun.dcvDiffuse = {1.0f, 1.0f, 1.0f, 1.0f};
            sun.dcvAmbient = {0.3f, 0.3f, 0.3f, 1.0f};
            sun.dvDirection = {0.2f, 0.5f, -0.8f};
            EXPECT(devIface->SetLight(0u, &sun) == kD3D_OK);
            EXPECT(devIface->LightEnable(0u, TRUE) == kD3D_OK);

            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
            SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &view);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj);
            devIface->SetViewport(const_cast<D3DVIEWPORT7*>(&mainVp));
            devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGVERTEXMODE, kD3DFOG_EXP2);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGTABLEMODE, kD3DFOG_NONE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGCOLOR, 0xFF8C8C8Cu);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGDENSITY, FloatToDwordBits(0.004f));

            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF8C8C8Cu, 1.0f, 0u) == kD3D_OK);

            // Untextured high-contrast caster triangle (left) for FXAA + CSM.
            devIface->SetTexture(0u, nullptr);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kWorldTexFvf, const_cast<WorldTexVert*>(diagCasterTri), 3u, 0u) == kD3D_OK);

            // Textured mipmapped dark terrain wall (bottom-right) with linear+mip-linear filter
            // so Pass A builds AF=1x sampler while Pass B builds AF=16x sampler.
            devIface->SetTexture(0u, mipTexIface);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE);
            devIface->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE);
            devIface->SetTextureStageState(0u, kD3DTSS_COLORARG2, kD3DTA_DIFFUSE);
            devIface->SetTextureStageState(0u, kD3DTSS_MAGFILTER, kD3DTFG_LINEAR);
            devIface->SetTextureStageState(0u, kD3DTSS_MINFILTER, kD3DTFN_LINEAR);
            devIface->SetTextureStageState(0u, kD3DTSS_MIPFILTER, kD3DTFP_LINEAR);
            SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kWorldTexFvf, const_cast<WorldTexVert*>(darkTerrainWall), 6u, 0u) == kD3D_OK);
            SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
            devIface->SetTexture(0u, nullptr);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

            BwDx7DynamicLight warmLight{};
            warmLight.type = kDynamicLightTypePoint;
            warmLight.sourceId = 9001u;
            warmLight.pos[0] = 3.0f;
            warmLight.pos[1] = 0.5f;
            warmLight.pos[2] = kBaseZ - 3.75f;
            warmLight.radius = 8.0f;
            warmLight.color[0] = 1.0f;
            warmLight.color[1] = 0.55f;
            warmLight.color[2] = 0.15f;
            warmLight.intensity = 1.6f;
            SubmitBridgeLight(&warmLight);
            SubmitBridgeLootMarkers(kMarkers, 1u);
            SubmitBridgePauseOverlay(kPauseSegs, 1u, kPauseMarkers, 1u);

            MarkBridgeWorldGeometryEnd();
            MarkBridgeWorldEnd();

            // Post-WorldEnd bright magenta 2D HUD quad (must appear ONLY on live backbuffer).
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(hudQuad), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->EndScene() == kD3D_OK);
            EXPECT(devIface->LightEnable(0u, FALSE) == kD3D_OK);
        };

        // --- Part A: Dual-Pass WorldEnd F10 PNG Pair Capture ---
        backend->GetStateCache().Reset();
        const D3D11SurfaceSyncStats statsPre = backend->GetStats();
        backend->GetCaptureController().RequestScreenshot();
        renderMissionFrameWithHud();
        const D3D11SurfaceSyncStats statsPost = backend->GetStats();
        const D3D11StateCacheStats cacheAfterDual = backend->GetStateCache().GetStats();

        // Pass A must NOT run CSM, SSAO, FXAA, Pause Overlay, or Loot Overlay (each executes strictly once for Pass B / live screen).
        EXPECT(statsPost.csmPassesRendered == statsPre.csmPassesRendered + kCsmCascadeCount);
        EXPECT(statsPost.ssaoPassesRendered == statsPre.ssaoPassesRendered + 1u);
        EXPECT(statsPost.fxaaPassesRendered == statsPre.fxaaPassesRendered + 1u);
        EXPECT(statsPost.pauseOverlayPassesRendered == statsPre.pauseOverlayPassesRendered + 1u);
        EXPECT(statsPost.lootOverlayPassesRendered == statsPre.lootOverlayPassesRendered + 1u);

        // Both AF=1x (Pass A) and AF=16x (Pass B) sampler states must exist in the state cache.
        EXPECT(cacheAfterDual.samplerCount >= 2u);

        backend->GetCaptureController().WaitForPendingWrites();
        const CaptureStats capStats = backend->GetCaptureController().GetStats();
        EXPECT(capStats.dualPassCaptures == 1u);
        EXPECT(capStats.screenshotsWritten == 1u);
        EXPECT(capStats.screenshotsFailed == 0u);

        std::wstring vanillaPngPath;
        std::wstring bwPngPath;
        backend->GetCaptureController().GetLastSavedScreenshotPaths(vanillaPngPath, bwPngPath);
        EXPECT(!vanillaPngPath.empty() && vanillaPngPath.find(L"_before_vanilla.png") != std::wstring::npos);
        EXPECT(!bwPngPath.empty() && bwPngPath.find(L"_after_bw.png") != std::wstring::npos);
        EXPECT(std::filesystem::exists(vanillaPngPath));
        EXPECT(std::filesystem::exists(bwPngPath));

        std::vector<uint8_t> vanillaImg, bwImg, liveImg;
        uint32_t vw = 0u, vh = 0u, bwW = 0u, bwH = 0u, lw = 0u, lh = 0u;
        EXPECT(ReadPngToRgba8Wic(vanillaPngPath, vanillaImg, vw, vh));
        EXPECT(ReadPngToRgba8Wic(bwPngPath, bwImg, bwW, bwH));
        EXPECT(backend->ReadbackTexture2D(mainRt->GetGpuTexture(), 0u, liveImg, lw, lh));
        EXPECT(vw == kW && vh == kH && bwW == kW && bwH == kH && lw == kW && lh == kH);

        if (vanillaImg.size() == kW * kH * 4u &&
            bwImg.size() == kW * kH * 4u &&
            liveImg.size() == kW * kH * 4u) {
            // 1. Neither Pass A nor Pass B contains ANY magenta 2D HUD pixels; live backbuffer DOES!
            EXPECT(countMagentaHudPixels(vanillaImg) == 0u);
            EXPECT(countMagentaHudPixels(bwImg) == 0u);
            EXPECT(countMagentaHudPixels(liveImg) >= 1500u);

            // 2. Neither Pass A nor Pass B contains Loot Overlay or Tactical Pause Overlay pixels; live backbuffer DOES!
            const uint8_t* crateVanilla = pxAt(vanillaImg, cratePx, cratePy);
            const uint8_t* crateBw = pxAt(bwImg, cratePx, cratePy);
            const uint8_t* crateLive = pxAt(liveImg, cratePx, cratePy);
            EXPECT(crateVanilla[0] < 180u);
            EXPECT(crateBw[0] < 180u);
            EXPECT(crateLive[0] > 235u && crateLive[1] >= 195u && crateLive[2] < 90u);

            const uint8_t* pauseVanilla = pxAt(vanillaImg, pauseMidPx, pauseMidPy);
            const uint8_t* pauseBw = pxAt(bwImg, pauseMidPx, pauseMidPy);
            const uint8_t* pauseLive = pxAt(liveImg, pauseMidPx, pauseMidPy);
            EXPECT(pauseVanilla[1] < 165u && std::abs(static_cast<int>(pauseVanilla[1]) - static_cast<int>(pauseVanilla[0])) < 10);
            EXPECT(pauseBw[1] < 165u && std::abs(static_cast<int>(pauseBw[1]) - static_cast<int>(pauseBw[0])) < 10);
            EXPECT(pauseLive[1] > 150u && pauseLive[1] > pauseLive[0] + 30u);

            // 3. Pass A (Vanilla) has NO dynamic lights and NO FXAA; Pass B (BW) has BOTH!
            const uint8_t* wallVanilla = pxAt(vanillaImg, 136u, 148u);
            const uint8_t* wallBw = pxAt(bwImg, 136u, 148u);
            EXPECT(wallVanilla[0] < 65u && std::abs(static_cast<int>(wallVanilla[0]) - static_cast<int>(wallVanilla[2])) < 10);
            EXPECT(wallBw[0] > 70u && wallBw[0] > wallBw[2] + 20u);

            EXPECT(countTriAntiAliased(vanillaImg) == 0u);
            EXPECT(countTriAntiAliased(bwImg) >= 20u);

            // 4. Pass A and Pass B differ visibly.
            EXPECT(std::memcmp(vanillaImg.data(), bwImg.data(), vanillaImg.size()) != 0);
        }

        // --- Part B: F9 Live Vanilla Preview & Post-HUD Corner Status Dot ---
        const uint64_t recFramesBefore = devImpl->GetRecordedFrameCount();
        const D3D11SurfaceSyncStats statsPreF9 = backend->GetStats();
        backend->GetCaptureController().SetLiveVanillaPreview(true);
        renderMissionFrameWithHud();
        const D3D11SurfaceSyncStats statsPostF9 = backend->GetStats();

        // WorldRecorder stays armed when Capture.Enabled=1 even during F9 Live Vanilla Preview.
        EXPECT(devImpl->GetRecordedFrameCount() == recFramesBefore + 1u);
        // Live Vanilla Preview skips CSM, SSAO, FXAA, Pause Overlay, and Loot Overlay.
        EXPECT(statsPostF9.csmPassesRendered == statsPreF9.csmPassesRendered);
        EXPECT(statsPostF9.ssaoPassesRendered == statsPreF9.ssaoPassesRendered);
        EXPECT(statsPostF9.fxaaPassesRendered == statsPreF9.fxaaPassesRendered);
        EXPECT(statsPostF9.pauseOverlayPassesRendered == statsPreF9.pauseOverlayPassesRendered);
        EXPECT(statsPostF9.lootOverlayPassesRendered == statsPreF9.lootOverlayPassesRendered);

        std::vector<uint8_t> liveF9Img;
        EXPECT(backend->ReadbackTexture2D(mainRt->GetGpuTexture(), 0u, liveF9Img, lw, lh));
        if (liveF9Img.size() == kW * kH * 4u) {
            // Live backbuffer shows Vanilla world (dark unlit wall, zero FXAA) + intact magenta 2D HUD!
            const uint8_t* wallF9 = pxAt(liveF9Img, 136u, 148u);
            EXPECT(wallF9[0] < 65u && std::abs(static_cast<int>(wallF9[0]) - static_cast<int>(wallF9[2])) < 10);
            EXPECT(countTriAntiAliased(liveF9Img) == 0u);
            EXPECT(countMagentaHudPixels(liveF9Img) >= 1500u);
        }

        // PresentSurface draws TopCenter PAUSE banner (when active) AND 10x10 amber corner dot onto
        // swapchain backbuffer (NOT onto mainRt). For 192x192, dot sits at x in [170..179], y in [12..21] -> center (174, 16).
        const BwDx7PauseBannerState activePauseBanner{1u, bw::dx7_bridge::kPauseBannerLangEn, 0u, 0u};
        SetBridgePauseBanner(&activePauseBanner);
        const D3D11SurfaceSyncStats statsPrePresent = backend->GetStats();
        EXPECT(backend->PresentSurface(mainRt, nullptr, nullptr) == kDD_OK);
        const D3D11SurfaceSyncStats statsPostPresent = backend->GetStats();
        EXPECT(statsPostPresent.pauseBannersRendered == statsPrePresent.pauseBannersRendered + 1u);
        std::vector<uint8_t> presentedAmber;
        uint32_t pw = 0u, ph = 0u;
        EXPECT(backend->ReadbackSwapChainBackBuffer(presentedAmber, pw, ph));
        EXPECT(pw == kW && ph == kH);
        if (presentedAmber.size() == kW * kH * 4u) {
            const uint8_t* dotAmber = pxAt(presentedAmber, 174u, 16u);
            EXPECT(dotAmber[0] > 220u && dotAmber[1] > 150u && dotAmber[2] < 50u);
            // mainRt itself must remain completely untouched by the corner dot.
            const uint8_t* rtCorner = pxAt(liveF9Img, 174u, 16u);
            EXPECT(rtCorner[0] < 180u);
        }

        // Active video recording overrides dot to red on swapchain backbuffer.
        backend->GetCaptureController().SetVideoRecordingForTest(true);
        EXPECT(backend->PresentSurface(mainRt, nullptr, nullptr) == kDD_OK);
        std::vector<uint8_t> presentedRed;
        EXPECT(backend->ReadbackSwapChainBackBuffer(presentedRed, pw, ph));
        if (presentedRed.size() == kW * kH * 4u) {
            const uint8_t* dotRed = pxAt(presentedRed, 174u, 16u);
            EXPECT(dotRed[0] > 210u && dotRed[1] < 60u && dotRed[2] < 60u);
        }

        const BwDx7PauseBannerState offPauseBanner{};
        SetBridgePauseBanner(&offPauseBanner);

        backend->GetCaptureController().SetVideoRecordingForTest(false);
        backend->GetCaptureController().SetLiveVanillaPreview(false);
        backend->SetCaptureConfigOverride(false, Dx7CaptureConfig{});
        backend->SetShadowsConfigOverride(false, ShadowsConfig{});
        backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
    }

    if (devIface) devIface->Release();
    if (mipTexIface) mipTexIface->Release();
    if (mainZIface) mainZIface->Release();
    if (mainRtIface) mainRtIface->Release();
    if (d3d) d3d->Release();
    if (backend) {
        backend->Shutdown();
        EXPECT(backend->GetLastShutdownDeviceRefCount() == 0u);
    }
    dd->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    ResetBridgeState();
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

void TestCaptureVideoDimensionsAndFfmpegCommandLine() {
    using namespace bw::dx7;

    // 1. Even-dimension aspect-preserving calculation (ComputeCaptureVideoDimensions).
    uint32_t w = 0u, h = 0u;

    // 4K -> 1440p and 4K -> 1080p and 4K -> 720p
    ComputeCaptureVideoDimensions(3840u, 2160u, 1440u, w, h);
    EXPECT(w == 2560u && h == 1440u);
    ComputeCaptureVideoDimensions(3840u, 2160u, 1080u, w, h);
    EXPECT(w == 1920u && h == 1080u);
    ComputeCaptureVideoDimensions(3840u, 2160u, 720u, w, h);
    EXPECT(w == 1280u && h == 720u);

    // Upscaling prevented when srcH <= targetMaxHeight
    ComputeCaptureVideoDimensions(1920u, 1080u, 1440u, w, h);
    EXPECT(w == 1920u && h == 1080u);
    ComputeCaptureVideoDimensions(1280u, 720u, 1440u, w, h);
    EXPECT(w == 1280u && h == 720u);
    ComputeCaptureVideoDimensions(2560u, 1440u, 1440u, w, h);
    EXPECT(w == 2560u && h == 1440u);

    // Odd source dimensions rounded down to even >= 2 when not downscaling
    ComputeCaptureVideoDimensions(1921u, 1081u, 1440u, w, h);
    EXPECT(w == 1920u && h == 1080u && (w % 2u == 0u) && (h % 2u == 0u));
    ComputeCaptureVideoDimensions(3u, 3u, 1440u, w, h);
    EXPECT(w == 2u && h == 2u);
    ComputeCaptureVideoDimensions(1u, 1u, 1440u, w, h);
    EXPECT(w == 2u && h == 2u);

    // Aspect-preserving even rounding when downscaling (including odd inputs & ultrawide)
    ComputeCaptureVideoDimensions(2561u, 1441u, 1440u, w, h);
    EXPECT(w == 2560u && h == 1440u && (w % 2u == 0u) && (h % 2u == 0u));
    ComputeCaptureVideoDimensions(1366u, 768u, 720u, w, h);
    EXPECT(w == 1280u && h == 720u && (w % 2u == 0u) && (h % 2u == 0u));
    ComputeCaptureVideoDimensions(3440u, 1440u, 1080u, w, h);
    EXPECT(w == 2580u && h == 1080u && (w % 2u == 0u) && (h % 2u == 0u));
    ComputeCaptureVideoDimensions(640u, 512u, 480u, w, h);
    EXPECT(w == 600u && h == 480u);

    // Zero inputs return 0x0
    ComputeCaptureVideoDimensions(0u, 1080u, 1080u, w, h);
    EXPECT(w == 0u && h == 0u);
    ComputeCaptureVideoDimensions(1920u, 0u, 1080u, w, h);
    EXPECT(w == 0u && h == 0u);

    // 2. FFmpeg command-line construction (NVENC primary + libx264 fallback + quoted paths with spaces).
    const std::wstring exeWithSpaces = L"C:\\Program Files\\FFmpeg Tool\\bin\\ffmpeg.exe";
    const std::wstring outWithSpaces = L"D:\\My Captures\\clip_20261228_120000_before_vanilla.mp4";

    const std::wstring nvencCmd = BuildFfmpegCommandLine(
        exeWithSpaces, 2560u, 1440u, 60u, VideoEncoderMode::Nvenc, outWithSpaces
    );
    EXPECT(nvencCmd.find(L"\"C:\\Program Files\\FFmpeg Tool\\bin\\ffmpeg.exe\"") == 0u);
    EXPECT(nvencCmd.find(L"-y -hide_banner -loglevel warning -f rawvideo -pixel_format rgba -video_size 2560x1440 -framerate 60 -i pipe:0") != std::wstring::npos);
    EXPECT(nvencCmd.find(L"-c:v h264_nvenc -preset p4 -rc vbr -cq 16 -b:v 0 -pix_fmt yuv420p -movflags +faststart") != std::wstring::npos);
    EXPECT(nvencCmd.find(L"\"D:\\My Captures\\clip_20261228_120000_before_vanilla.mp4\"") != std::wstring::npos);
    EXPECT(nvencCmd.find(L"libx264") == std::wstring::npos);

    const std::wstring x264Cmd = BuildFfmpegCommandLine(
        exeWithSpaces, 1920u, 1080u, 30u, VideoEncoderMode::Libx264, outWithSpaces
    );
    EXPECT(x264Cmd.find(L"\"C:\\Program Files\\FFmpeg Tool\\bin\\ffmpeg.exe\"") == 0u);
    EXPECT(x264Cmd.find(L"-y -hide_banner -loglevel warning -f rawvideo -pixel_format rgba -video_size 1920x1080 -framerate 30 -i pipe:0") != std::wstring::npos);
    EXPECT(x264Cmd.find(L"-c:v libx264 -preset veryfast -crf 16 -pix_fmt yuv420p -movflags +faststart") != std::wstring::npos);
    EXPECT(x264Cmd.find(L"\"D:\\My Captures\\clip_20261228_120000_before_vanilla.mp4\"") != std::wstring::npos);
    EXPECT(x264Cmd.find(L"h264_nvenc") == std::wstring::npos);

    // 3. FFmpeg executable path resolution (fallback to PATH when configured path does not exist).
    Dx7CaptureConfig missingCfg{};
    missingCfg.ffmpegPath = L"Z:\\NonExistentFolder\\definitely_missing_ffmpeg.exe";
    EXPECT(ResolveFfmpegExecutablePath(missingCfg) == L"ffmpeg.exe");

    const std::filesystem::path tempDir = MakeUniqueTempDir(L"ffmpeg_resolve");
    const std::filesystem::path fakeExe = tempDir / L"ffmpeg.exe";
    {
        std::ofstream ofs(fakeExe, std::ios::binary);
        ofs << "stub";
    }
    Dx7CaptureConfig existingCfg{};
    existingCfg.ffmpegPath = fakeExe.wstring();
    EXPECT(ResolveFfmpegExecutablePath(existingCfg) == fakeExe.wstring());

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

void TestCapturePairedFrameQueueBackpressure() {
    using namespace bw::dx7;

    // 1. Deterministic FIFO ordering and drop-both backpressure invariant.
    PairedFrameQueue q(3u);
    constexpr size_t kFrameBytes = 16u;

    auto makeTaggedPair = [&](uint8_t tag) {
        VideoFramePair p{};
        p.width = 2u;
        p.height = 2u;
        p.vanillaRgba = q.AcquireBuffer(kFrameBytes);
        p.bwRgba = q.AcquireBuffer(kFrameBytes);
        std::fill(p.vanillaRgba.begin(), p.vanillaRgba.end(), tag);
        std::fill(p.bwRgba.begin(), p.bwRgba.end(), static_cast<uint8_t>(tag + 100u));
        return p;
    };

    EXPECT(q.Push(makeTaggedPair(1u)));
    EXPECT(q.Push(makeTaggedPair(2u)));
    EXPECT(q.Push(makeTaggedPair(3u)));
    // Queue is now full (3/3): incoming pairs 4 and 5 must drop BOTH A and B together!
    EXPECT(!q.Push(makeTaggedPair(4u)));
    EXPECT(!q.Push(makeTaggedPair(5u)));

    const PairedFrameQueueStats stFull = q.GetStats();
    EXPECT(stFull.capacity == 3u);
    EXPECT(stFull.currentSize == 3u);
    EXPECT(stFull.pushedPairs == 3u);
    EXPECT(stFull.droppedPairs == 2u);

    // Close queue and verify clean drain returns all 3 queued pairs in exact FIFO order.
    q.Close();
    uint64_t writtenA = 0u;
    uint64_t writtenB = 0u;
    std::vector<uint8_t> poppedTags;
    VideoFramePair popped{};
    while (q.PopWait(popped)) {
        EXPECT(popped.vanillaRgba.size() == kFrameBytes && popped.bwRgba.size() == kFrameBytes);
        EXPECT(popped.bwRgba[0] == static_cast<uint8_t>(popped.vanillaRgba[0] + 100u));
        poppedTags.push_back(popped.vanillaRgba[0]);
        ++writtenA;
        ++writtenB;
        q.RecycleBuffer(std::move(popped.vanillaRgba));
        q.RecycleBuffer(std::move(popped.bwRgba));
    }
    EXPECT(writtenA == 3u && writtenB == 3u && writtenA == writtenB);
    EXPECT(poppedTags.size() == 3u && poppedTags[0] == 1u && poppedTags[1] == 2u && poppedTags[2] == 3u);
    EXPECT(q.GetStats().poppedPairs == 3u);

    // 2. Concurrent producer/consumer backpressure stress: writtenA == writtenB and strict lockstep tags.
    q.Reset(4u);
    constexpr uint32_t kTotalProduced = 48u;
    uint64_t mtWrittenA = 0u;
    uint64_t mtWrittenB = 0u;
    bool mtOrderOk = true;
    uint8_t lastTag = 0u;

    std::thread consumer([&]() {
        VideoFramePair p{};
        while (q.PopWait(p)) {
            const uint8_t tagA = p.vanillaRgba.empty() ? 0u : p.vanillaRgba[0];
            const uint8_t tagB = p.bwRgba.empty() ? 0u : p.bwRgba[0];
            if (tagB != static_cast<uint8_t>(tagA + 100u) || tagA <= lastTag) {
                mtOrderOk = false;
            }
            lastTag = tagA;
            ++mtWrittenA;
            ++mtWrittenB;
            q.RecycleBuffer(std::move(p.vanillaRgba));
            q.RecycleBuffer(std::move(p.bwRgba));
            if ((mtWrittenA % 3u) == 0u) {
                Sleep(1u); // Force backpressure drops
            }
        }
    });

    for (uint32_t i = 1u; i <= kTotalProduced; ++i) {
        (void)q.Push(makeTaggedPair(static_cast<uint8_t>(i)));
    }
    q.Close();
    consumer.join();

    const PairedFrameQueueStats stMt = q.GetStats();
    EXPECT(mtOrderOk);
    EXPECT(mtWrittenA == mtWrittenB);
    EXPECT(mtWrittenA == stMt.pushedPairs);
    EXPECT(stMt.pushedPairs + stMt.droppedPairs == kTotalProduced);
    EXPECT(stMt.poppedPairs == stMt.pushedPairs);
}

void TestCaptureF10MenuNonCarryoverAndMissionF11GatingWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    const int64_t baselineSurf = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();
    const std::filesystem::path tempDir = MakeUniqueTempDir(L"cap_f10_f11_gating");

    ResetBridgeState();

    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"BwDx7CaptureGatingWnd";
    RegisterClassW(&wc);
    constexpr uint32_t kW = 128u;
    constexpr uint32_t kH = 128u;
    HWND hwnd = CreateWindowExW(
        0u, wc.lpszClassName, L"CaptureGatingTest", WS_POPUP,
        0, 0, static_cast<int>(kW), static_cast<int>(kH),
        nullptr, nullptr, wc.hInstance, nullptr
    );
    EXPECT(hwnd != nullptr);

    IDirectDraw7* dd = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd);
    if (!ddImpl || !hwnd) {
        if (dd) dd->Release();
        if (hwnd) DestroyWindow(hwnd);
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        return;
    }

    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);
    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
    EXPECT(backend != nullptr && backend->IsInitialized());
    if (backend) {
        EXPECT(backend->EnsureSwapChain(hwnd, kW, kH, false));
    }

    IDirect3D7* d3d = nullptr;
    EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

    DDSURFACEDESC2 rtDesc{};
    rtDesc.dwSize = sizeof(rtDesc);
    rtDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    rtDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY;
    rtDesc.dwWidth = kW;
    rtDesc.dwHeight = kH;
    rtDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainRtIface = nullptr;
    EXPECT(dd->CreateSurface(&rtDesc, &mainRtIface, nullptr) == kDD_OK);
    auto* mainRt = Dx7Surface::FromInterface(mainRtIface);

    IDirect3DDevice7* devIface = nullptr;
    EXPECT(d3d && mainRtIface && d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRtIface, &devIface) == kD3D_OK);

    if (backend && devIface && mainRt) {
        struct GuiVert {
            float sx, sy, sz, rhw;
            DWORD diffuse;
        };
        constexpr DWORD kGuiFvf = kD3DFVF_XYZRHW | kD3DFVF_DIFFUSE;
        const GuiVert fullQuad[6] = {
            {0.0f, 0.0f, 0.5f, 1.0f, 0xFF336699u},
            {static_cast<float>(kW), 0.0f, 0.5f, 1.0f, 0xFF336699u},
            {static_cast<float>(kW), static_cast<float>(kH), 0.5f, 1.0f, 0xFF336699u},
            {0.0f, 0.0f, 0.5f, 1.0f, 0xFF336699u},
            {static_cast<float>(kW), static_cast<float>(kH), 0.5f, 1.0f, 0xFF336699u},
            {0.0f, static_cast<float>(kH), 0.5f, 1.0f, 0xFF336699u},
        };

        GraphicsConfig gc{};
        gc.maxFps = 0;
        gc.ssao = false;
        gc.fxaa = false;
        gc.dynamicLights = false;
        backend->SetGraphicsConfigOverride(true, gc);

        Dx7CaptureConfig capCfg{};
        capCfg.enabled = true;
        capCfg.outputDir = tempDir.wstring();
        capCfg.videoHeight = 480;
        capCfg.videoFps = 60;
        backend->SetCaptureConfigOverride(true, capCfg);

        auto renderNonWorldFrame = [&](SceneMode mode) {
            SetBridgeSceneMode(static_cast<uint32_t>(mode));
            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET, 0xFF102030u, 1.0f, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(fullQuad), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->EndScene() == kD3D_OK);
        };

        // Simulates live soa.exe RenderFrame order: BeginScene runs under SceneMode::Unknown,
        // then HookedMissionRender pushes SceneMode::Mission, draws + fires WorldEnd, pops to Unknown,
        // then EndScene runs under SceneMode::Unknown.
        auto renderLiveStyleMissionFrame = [&]() {
            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Unknown));
            EXPECT(devIface->BeginScene() == kD3D_OK);
            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET, 0xFF204060u, 1.0f, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(fullQuad), 6u, 0u) == kD3D_OK);
            MarkBridgeWorldEnd();
            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Unknown));
            EXPECT(devIface->EndScene() == kD3D_OK);
        };

        Dx7CaptureController& capCtrl = backend->GetCaptureController();

        // 1. CAP-01 f1 Regression: F10 armed in Main Menu is cleared at EndScene and NEVER carries over to Mission.
        capCtrl.RequestScreenshot();
        EXPECT(capCtrl.HasPendingScreenshot(capCfg));
        renderNonWorldFrame(SceneMode::Start);
        EXPECT(!capCtrl.HasPendingScreenshot(capCfg));

        renderLiveStyleMissionFrame();
        capCtrl.WaitForPendingWrites();
        EXPECT(capCtrl.GetStats().screenshotsWritten == 0u);
        EXPECT(capCtrl.GetStats().dualPassCaptures == 0u);

        // 2. F10 armed in Bunker without WorldEnd is also cleared at EndScene and does not carry over.
        capCtrl.RequestScreenshot();
        renderNonWorldFrame(SceneMode::Bunker);
        EXPECT(!capCtrl.HasPendingScreenshot(capCfg));
        renderLiveStyleMissionFrame();
        capCtrl.WaitForPendingWrites();
        EXPECT(capCtrl.GetStats().screenshotsWritten == 0u);

        // 3. F10 armed right before BeginScene during an active Mission (even while SceneMode is Unknown
        // at BeginScene, matching live soa.exe) MUST still capture cleanly!
        capCtrl.RequestScreenshot();
        renderLiveStyleMissionFrame();
        capCtrl.WaitForPendingWrites();
        EXPECT(capCtrl.GetStats().screenshotsWritten == 1u);

        // 4. F11 armed in Main Menu or Bunker is strictly ignored and does not carry over to Mission.
        std::atomic<uint32_t> sinkPairs{0u};
        capCtrl.SetVideoFrameSinkForTest([&](const VideoFramePair&) {
            sinkPairs.fetch_add(1u, std::memory_order_relaxed);
            return true;
        });

        capCtrl.RequestVideoToggle();
        renderNonWorldFrame(SceneMode::Start);
        EXPECT(!capCtrl.IsVideoRecording(capCfg));
        renderLiveStyleMissionFrame();
        EXPECT(!capCtrl.IsVideoRecording(capCfg));

        // Bunker with WorldEnd must also refuse F11 start.
        capCtrl.RequestVideoToggle();
        SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Bunker));
        EXPECT(devIface->BeginScene() == kD3D_OK);
        EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET, 0xFF182838u, 1.0f, 0u) == kD3D_OK);
        MarkBridgeWorldEnd();
        EXPECT(devIface->EndScene() == kD3D_OK);
        EXPECT(!capCtrl.IsVideoRecording(capCfg));

        // 5. F11 pressed right before BeginScene in active Mission starts recording,
        // engages VideoFps QPC pacer in PresentSurface, and auto-stops + drains on leaving Mission!
        EXPECT(backend->PresentSurface(mainRt, nullptr, nullptr) == kDD_OK);
        EXPECT(backend->GetLastPresentMaxFps() == 0);

        capCtrl.RequestVideoToggle();
        renderLiveStyleMissionFrame();
        EXPECT(capCtrl.IsVideoRecording(capCfg));

        // While recording is active, PresentSurface paces at cfg.videoFps (60) over MaxFps=0.
        EXPECT(backend->PresentSurface(mainRt, nullptr, nullptr) == kDD_OK);
        EXPECT(backend->GetLastPresentMaxFps() == 60);

        // Leaving Mission into Main Menu auto-stops recording, drains the 1 in-flight frame,
        // and restores MaxFps=0 on PresentSurface.
        renderNonWorldFrame(SceneMode::Start);
        EXPECT(!capCtrl.IsVideoRecording(capCfg));
        EXPECT(sinkPairs.load(std::memory_order_acquire) == 1u);

        EXPECT(backend->PresentSurface(mainRt, nullptr, nullptr) == kDD_OK);
        EXPECT(backend->GetLastPresentMaxFps() == 0);

        capCtrl.SetVideoFrameSinkForTest(nullptr);
        backend->SetCaptureConfigOverride(false, Dx7CaptureConfig{});
        backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
    }

    if (devIface) devIface->Release();
    if (mainRtIface) mainRtIface->Release();
    if (d3d) d3d->Release();
    if (backend) {
        backend->Shutdown();
        EXPECT(backend->GetLastShutdownDeviceRefCount() == 0u);
    }
    dd->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    ResetBridgeState();
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

void TestCaptureDownsampleAndAsyncStagingRingWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    const int64_t baselineSurf = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    ResetBridgeState();

    IDirectDraw7* dd = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd);
    EXPECT(ddImpl != nullptr);
    if (!ddImpl) {
        if (dd) dd->Release();
        return;
    }

    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);
    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
    EXPECT(backend != nullptr && backend->IsInitialized() && backend->AreCaptureDownsampleShadersReady());

    // Part A: Direct BGRA -> RGBA channel-order swizzle & 2x GPU downsample verification.
    if (backend) {
        D3D11_TEXTURE2D_DESC bgraDesc{};
        bgraDesc.Width = 16u;
        bgraDesc.Height = 16u;
        bgraDesc.MipLevels = 1u;
        bgraDesc.ArraySize = 1u;
        bgraDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        bgraDesc.SampleDesc.Count = 1u;
        bgraDesc.Usage = D3D11_USAGE_DEFAULT;
        bgraDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        // BGRA byte layout: B=16, G=128, R=240, A=64 -> GPU downsample into R8G8B8A8_UNORM must yield RGBA=(240, 128, 16, 255).
        std::vector<uint8_t> initA(16u * 16u * 4u);
        std::vector<uint8_t> initB(16u * 16u * 4u);
        for (size_t i = 0u; i < 16u * 16u; ++i) {
            initA[i * 4u + 0u] = 16u;  initA[i * 4u + 1u] = 128u; initA[i * 4u + 2u] = 240u; initA[i * 4u + 3u] = 64u;
            initB[i * 4u + 0u] = 220u; initB[i * 4u + 1u] = 90u;  initB[i * 4u + 2u] = 30u;  initB[i * 4u + 3u] = 32u;
        }
        D3D11_SUBRESOURCE_DATA sdA{initA.data(), 16u * 4u, 0u};
        D3D11_SUBRESOURCE_DATA sdB{initB.data(), 16u * 4u, 0u};
        ID3D11Texture2D* texA = nullptr;
        ID3D11Texture2D* texB = nullptr;
        EXPECT(SUCCEEDED(backend->GetDevice()->CreateTexture2D(&bgraDesc, &sdA, &texA)));
        EXPECT(SUCCEEDED(backend->GetDevice()->CreateTexture2D(&bgraDesc, &sdB, &texB)));
        if (texA && texB) {
            std::vector<uint8_t> rbA, rbB;
            bool hasRb = true;
            EXPECT(backend->SubmitCaptureVideoRingPair(texA, texB, 8u, 8u, rbA, rbB, hasRb));
            EXPECT(!hasRb); // Frame 0 primes slot 0

            uint32_t dw = 0u, dh = 0u;
            EXPECT(backend->DrainNextCaptureVideoRingPair(rbA, rbB, dw, dh));
            EXPECT(dw == 8u && dh == 8u && rbA.size() == 8u * 8u * 4u && rbB.size() == 8u * 8u * 4u);
            if (rbA.size() == 8u * 8u * 4u && rbB.size() == 8u * 8u * 4u) {
                EXPECT(PixelNear(rbA.data(), 240u, 128u, 16u, 255u, 2u));
                EXPECT(PixelNear(rbB.data(), 30u, 90u, 220u, 255u, 2u));
            }
            EXPECT(!backend->DrainNextCaptureVideoRingPair(rbA, rbB, dw, dh));
            backend->ReleaseCaptureAsyncRing();
        }
        if (texA) texA->Release();
        if (texB) texB->Release();
    }

    // Part B: 4 consecutive Dual-Pass Mission frames at 640x512 -> GPU downsample to 600x480
    // via 3-slot async staging ring + post-WorldEnd magenta HUD + Loot Overlay exclusion.
    constexpr uint32_t kSrcW = 640u;
    constexpr uint32_t kSrcH = 512u;
    constexpr uint32_t kCapW = 600u;
    constexpr uint32_t kCapH = 480u;

    IDirect3D7* d3d = nullptr;
    EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

    DDSURFACEDESC2 rtDesc{};
    rtDesc.dwSize = sizeof(rtDesc);
    rtDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    rtDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY;
    rtDesc.dwWidth = kSrcW;
    rtDesc.dwHeight = kSrcH;
    rtDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainRtIface = nullptr;
    EXPECT(dd->CreateSurface(&rtDesc, &mainRtIface, nullptr) == kDD_OK);
    auto* mainRt = Dx7Surface::FromInterface(mainRtIface);

    DDSURFACEDESC2 zDesc{};
    zDesc.dwSize = sizeof(zDesc);
    zDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    zDesc.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY;
    zDesc.dwWidth = kSrcW;
    zDesc.dwHeight = kSrcH;
    zDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::Z24X8);
    IDirectDrawSurface7* mainZIface = nullptr;
    EXPECT(dd->CreateSurface(&zDesc, &mainZIface, nullptr) == kDD_OK);
    EXPECT(mainRtIface && mainZIface && mainRtIface->AddAttachedSurface(mainZIface) == kDD_OK);

    IDirect3DDevice7* devIface = nullptr;
    EXPECT(d3d && mainRtIface && d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRtIface, &devIface) == kD3D_OK);

    if (backend && devIface && mainRt) {
        struct WorldVert {
            float x, y, z;
            float nx, ny, nz;
            DWORD diffuse;
        };
        struct GuiVert {
            float sx, sy, sz, rhw;
            DWORD diffuse;
        };
        constexpr DWORD kWorldFvf = kD3DFVF_XYZ | kD3DFVF_NORMAL | kD3DFVF_DIFFUSE;
        constexpr DWORD kGuiFvf = kD3DFVF_XYZRHW | kD3DFVF_DIFFUSE;

        constexpr float kBaseZ = 100.0f;
        D3DMATRIX idMat = MakeIdentityD3DMatrix();
        D3DMATRIX view = MakeIdentityD3DMatrix();
        view.m[0][0] = 1.0f; view.m[0][1] = 0.0f; view.m[0][2] = 0.0f; view.m[0][3] = 0.0f;
        view.m[1][0] = 0.0f; view.m[1][1] = 0.0f; view.m[1][2] = 1.0f; view.m[1][3] = 0.0f;
        view.m[2][0] = 0.0f; view.m[2][1] = 1.0f; view.m[2][2] = 0.0f; view.m[2][3] = 0.0f;
        view.m[3][0] = 0.0f; view.m[3][1] = -kBaseZ; view.m[3][2] = 5.0f; view.m[3][3] = 1.0f;

        D3DMATRIX proj{};
        const float zNear = 1.0f;
        const float zFar = 100.0f;
        proj.m[0][0] = 1.0f;
        proj.m[1][1] = 1.0f;
        proj.m[2][2] = zFar / (zFar - zNear);
        proj.m[2][3] = 1.0f;
        proj.m[3][2] = (-zNear * zFar) / (zFar - zNear);
        const D3DVIEWPORT7 mainVp{0u, 0u, kSrcW, kSrcH, 0.0f, 1.0f};

        // Dark 3D wall in bottom-right illuminated by warm DynamicLight in Pass B only.
        const WorldVert darkWall[6] = {
            { 0.0f, 2.0f, kBaseZ - 6.0f, 0.0f, -1.0f, 0.0f, 0xFF242424u},
            { 0.0f, 2.0f, kBaseZ - 1.5f, 0.0f, -1.0f, 0.0f, 0xFF242424u},
            { 6.0f, 2.0f, kBaseZ - 1.5f, 0.0f, -1.0f, 0.0f, 0xFF242424u},
            { 0.0f, 2.0f, kBaseZ - 6.0f, 0.0f, -1.0f, 0.0f, 0xFF242424u},
            { 6.0f, 2.0f, kBaseZ - 1.5f, 0.0f, -1.0f, 0.0f, 0xFF242424u},
            { 6.0f, 2.0f, kBaseZ - 6.0f, 0.0f, -1.0f, 0.0f, 0xFF242424u},
        };

        // Bright magenta post-WorldEnd 2D HUD quad [20..140, 20..140] (must never leak into video streams).
        const GuiVert magentaHud[6] = {
            { 20.0f,  20.0f, 0.1f, 1.0f, 0xFFFF00FFu},
            {140.0f,  20.0f, 0.1f, 1.0f, 0xFFFF00FFu},
            {140.0f, 140.0f, 0.1f, 1.0f, 0xFFFF00FFu},
            { 20.0f,  20.0f, 0.1f, 1.0f, 0xFFFF00FFu},
            {140.0f, 140.0f, 0.1f, 1.0f, 0xFFFF00FFu},
            { 20.0f, 140.0f, 0.1f, 1.0f, 0xFFFF00FFu},
        };

        const BwDx7LootMarker kMarkers[1] = {
            {{0.4166667f, 0.0f, kBaseZ + 1.25f}, kLootMarkerKindCrate},
        };

        ShadowsConfig sc{};
        sc.enabled = false;
        backend->SetShadowsConfigOverride(true, sc);

        GraphicsConfig gc{};
        gc.ssao = false;
        gc.fxaa = true;
        gc.dynamicLights = true;
        gc.dynamicLightIntensity = 1.4f;
        gc.adaptiveFog = false;
        backend->SetGraphicsConfigOverride(true, gc);

        Dx7CaptureConfig capCfg{};
        capCfg.enabled = true;
        capCfg.videoHeight = 480; // 640x512 -> 600x480
        capCfg.videoFps = 60;
        backend->SetCaptureConfigOverride(true, capCfg);

        struct CapturedSummary {
            uint32_t width = 0u;
            uint32_t height = 0u;
            uint8_t bgBlueA = 0u;
            uint8_t bgBlueB = 0u;
            uint8_t alphaA = 0u;
            uint8_t alphaB = 0u;
            uint8_t wallRedA = 0u;
            uint8_t wallRedB = 0u;
            uint8_t wallBlueB = 0u;
            uint32_t magentaA = 0u;
            uint32_t magentaB = 0u;
            bool differs = false;
        };

        std::mutex sinkMutex;
        std::vector<CapturedSummary> captured;
        Dx7CaptureController& capCtrl = backend->GetCaptureController();
        capCtrl.SetVideoFrameSinkForTest([&](const VideoFramePair& pair) {
            CapturedSummary s{};
            s.width = pair.width;
            s.height = pair.height;
            const size_t expected = static_cast<size_t>(pair.width) * pair.height * 4u;
            if (pair.vanillaRgba.size() == expected && pair.bwRgba.size() == expected && pair.width > 10u && pair.height > 10u) {
                // Background pixel in top-right (away from HUD & wall) encodes frame index in blue channel.
                const size_t bgOff = (static_cast<size_t>(20u) * pair.width + (pair.width - 20u)) * 4u;
                s.bgBlueA = pair.vanillaRgba[bgOff + 2u];
                s.bgBlueB = pair.bwRgba[bgOff + 2u];
                s.alphaA = pair.vanillaRgba[bgOff + 3u];
                s.alphaB = pair.bwRgba[bgOff + 3u];

                // Wall sample in bottom-right quadrant (~72% x, ~78% y).
                const uint32_t wx = (pair.width * 72u) / 100u;
                const uint32_t wy = (pair.height * 78u) / 100u;
                const size_t wallOff = (static_cast<size_t>(wy) * pair.width + wx) * 4u;
                s.wallRedA = pair.vanillaRgba[wallOff + 0u];
                s.wallRedB = pair.bwRgba[wallOff + 0u];
                s.wallBlueB = pair.bwRgba[wallOff + 2u];

                for (size_t i = 0u; i < expected; i += 4u) {
                    if (pair.vanillaRgba[i + 0u] > 235u && pair.vanillaRgba[i + 1u] < 20u && pair.vanillaRgba[i + 2u] > 235u) {
                        ++s.magentaA;
                    }
                    if (pair.bwRgba[i + 0u] > 235u && pair.bwRgba[i + 1u] < 20u && pair.bwRgba[i + 2u] > 235u) {
                        ++s.magentaB;
                    }
                }
                s.differs = (std::memcmp(pair.vanillaRgba.data(), pair.bwRgba.data(), expected) != 0);
            }
            std::lock_guard<std::mutex> lock(sinkMutex);
            captured.push_back(s);
            return true;
        });

        // Arm F11 toggle before Frame 0 so Frame 0 immediately starts Mission recording.
        capCtrl.RequestVideoToggle();

        const uint8_t frameBlueMarkers[4] = {40u, 90u, 140u, 190u};
        for (uint32_t f = 0u; f < 4u; ++f) {
            const DWORD clearColor = 0xFF203000u | static_cast<DWORD>(frameBlueMarkers[f]);
            SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
            SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &view);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj);
            devIface->SetViewport(const_cast<D3DVIEWPORT7*>(&mainVp));
            devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
            devIface->SetTexture(0u, nullptr);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);

            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, clearColor, 1.0f, 0u) == kD3D_OK);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kWorldFvf, const_cast<WorldVert*>(darkWall), 6u, 0u) == kD3D_OK);

            BwDx7DynamicLight warmLight{};
            warmLight.type = kDynamicLightTypePoint;
            warmLight.sourceId = 9100u;
            warmLight.pos[0] = 3.0f;
            warmLight.pos[1] = 0.5f;
            warmLight.pos[2] = kBaseZ - 3.75f;
            warmLight.radius = 8.0f;
            warmLight.color[0] = 1.0f;
            warmLight.color[1] = 0.50f;
            warmLight.color[2] = 0.10f;
            warmLight.intensity = 1.6f;
            SubmitBridgeLight(&warmLight);
            SubmitBridgeLootMarkers(kMarkers, 1u);

            MarkBridgeWorldGeometryEnd();
            MarkBridgeWorldEnd();

            // Post-WorldEnd bright magenta 2D HUD quad (must appear ONLY on live mainRt, never in video).
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_FALSE);
            EXPECT(devIface->DrawPrimitive(kD3DPT_TRIANGLELIST, kGuiFvf, const_cast<GuiVert*>(magentaHud), 6u, 0u) == kD3D_OK);
            EXPECT(devIface->EndScene() == kD3D_OK);

            // Verify 2-frame pipeline prime: 0 pairs queued after frames 0 & 1,
            // 1 pair queued after frame 2, 2 pairs queued after frame 3.
            const uint64_t expectedQueued = (f < 2u) ? 0u : static_cast<uint64_t>(f - 1u);
            EXPECT(capCtrl.GetStats().videoPairsQueued == expectedQueued);
        }

        // Verify live mainRt DID receive the magenta HUD.
        {
            std::vector<uint8_t> liveImg;
            uint32_t lw = 0u, lh = 0u;
            EXPECT(backend->ReadbackTexture2D(mainRt->GetGpuTexture(), 0u, liveImg, lw, lh));
            EXPECT(lw == kSrcW && lh == kSrcH);
            const size_t hudOff = (static_cast<size_t>(60u) * kSrcW + 60u) * 4u;
            EXPECT(liveImg[hudOff + 0u] > 240u && liveImg[hudOff + 1u] < 15u && liveImg[hudOff + 2u] > 240u);
        }

        // Stop recording: drains remaining 2 in-flight staging slots in FIFO order and joins writer thread.
        capCtrl.StopVideoRecording(backend);
        EXPECT(!capCtrl.IsVideoRecording(capCfg));
        EXPECT(capCtrl.GetStats().videoPairsQueued == 4u);
        EXPECT(capCtrl.GetStats().videoPairsWritten == 4u);
        EXPECT(capCtrl.GetStats().videoPairsDropped == 0u);

        {
            std::lock_guard<std::mutex> lock(sinkMutex);
            EXPECT(captured.size() == 4u);
            for (size_t i = 0u; i < captured.size(); ++i) {
                const CapturedSummary& s = captured[i];
                EXPECT(s.width == kCapW && s.height == kCapH);
                EXPECT(s.alphaA == 255u && s.alphaB == 255u);
                EXPECT(s.magentaA == 0u && s.magentaB == 0u);
                EXPECT(s.differs);
                // Pass A wall stays dark neutral; Pass B wall is warmly lit by DynamicLight.
                EXPECT(s.wallRedA < 55u);
                EXPECT(s.wallRedB > 75u && s.wallRedB > s.wallBlueB + 25u);
                // Exact FIFO chronological order (Frames 0, 1, 2, 3) preserved through prime + drain.
                EXPECT(std::abs(static_cast<int>(s.bgBlueA) - static_cast<int>(frameBlueMarkers[i])) <= 2);
                EXPECT(std::abs(static_cast<int>(s.bgBlueB) - static_cast<int>(frameBlueMarkers[i])) <= 2);
            }
        }

        capCtrl.SetVideoFrameSinkForTest(nullptr);
        backend->SetCaptureConfigOverride(false, Dx7CaptureConfig{});
        backend->SetShadowsConfigOverride(false, ShadowsConfig{});
        backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
    }

    if (devIface) devIface->Release();
    if (mainZIface) mainZIface->Release();
    if (mainRtIface) mainRtIface->Release();
    if (d3d) d3d->Release();
    if (backend) {
        backend->Shutdown();
        EXPECT(backend->GetLastShutdownDeviceRefCount() == 0u);
    }
    dd->Release();
    ResetBridgeState();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}
#endif // BW_ENABLE_CAPTURE_AB

void TestStage5GpuGrassHelpersAndWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    const int64_t baselineSurf = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    // 1. Quality presets & pure CPU helpers (SelectNearestGrassBenders, UnpackTerrainDrawTriangles).
    {
        const GrassQualityPreset p0 = GetGrassQualityPreset(0u);
        const GrassQualityPreset p1 = GetGrassQualityPreset(1u);
        const GrassQualityPreset p2 = GetGrassQualityPreset(2u);
        const GrassQualityPreset p3 = GetGrassQualityPreset(3u);
        EXPECT(kGrassVertsPerTuft == 36u && kGrassVerticesPerTuft == 36u);
        EXPECT(kGrassMaxTuftsPerTriangle == 32u);
        EXPECT(kGrassFlagHasAtlas == (1u << 5));
        EXPECT(p0.frameCap == 0u && p0.baseDensity == 0.0f);
        EXPECT(p1.frameCap == 120000u && std::fabs(p1.baseDensity - 4.0f) < 1e-5f && std::fabs(p1.distanceScale - 0.70f) < 1e-5f);
        EXPECT(p2.frameCap == 240000u && std::fabs(p2.baseDensity - 9.0f) < 1e-5f && std::fabs(p2.distanceScale - 0.85f) < 1e-5f);
        EXPECT(p3.frameCap == 360000u && std::fabs(p3.baseDensity - 16.0f) < 1e-5f && std::fabs(p3.distanceScale - 1.00f) < 1e-5f);

        std::vector<BwDx7GrassBender> submitted;
        for (uint32_t i = 0u; i < 80u; ++i) {
            BwDx7GrassBender b{};
            // Place in reverse distance order to verify nearest-64 sorting.
            const float dist = static_cast<float>(80u - i);
            b.pos[0] = dist;
            b.pos[1] = 0.0f;
            b.pos[2] = 0.0f;
            b.radius = 2.0f;
            b.strength = 0.9f;
            b.flags = (i & 1u) ? kGrassBenderFlagVehicle : 0u;
            submitted.push_back(b);
        }
        // Append invalid entries (NaN, non-positive radius/strength) that must be filtered out.
        BwDx7GrassBender badNan{{std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f}, 2.0f, 1.0f, 0u};
        BwDx7GrassBender badRad{{0.1f, 0.0f, 0.0f}, 0.0f, 1.0f, 0u};
        BwDx7GrassBender badStr{{0.1f, 0.0f, 0.0f}, 2.0f, -0.5f, 0u};
        submitted.push_back(badNan);
        submitted.push_back(badRad);
        submitted.push_back(badStr);

        const float camPos[3] = {0.0f, 0.0f, 0.0f};
        GrassBendersConstants bCb{};
        const uint32_t selected = SelectNearestGrassBenders(submitted, camPos, true, bCb);
        EXPECT(selected == kMaxGrassBendersGpu);
        EXPECT(bCb.benderInfo[0] == kMaxGrassBendersGpu);
        EXPECT(std::fabs(bCb.posRadius[0][0] - 1.0f) < 1e-4f);
        EXPECT(std::fabs(bCb.posRadius[63][0] - 64.0f) < 1e-4f);

        // Disabled interactive flag must clear buffer and return 0.
        const uint32_t disabledCount = SelectNearestGrassBenders(submitted, camPos, false, bCb);
        EXPECT(disabledCount == 0u && bCb.benderInfo[0] == 0u);

        // UnpackTerrainDrawTriangles: TRIANGLESTRIP indexed 4-vert 2x2 quad -> 2 tris, area = 4.0.
        NormalizedFfpVertex qVerts[4]{};
        auto setVert = [](NormalizedFfpVertex& v, float x, float y, float u, float tv) {
            v.pos[0] = x; v.pos[1] = y; v.pos[2] = 0.0f; v.pos[3] = 1.0f;
            v.worldNormal[0] = 0.0f; v.worldNormal[1] = 0.0f; v.worldNormal[2] = 1.0f;
            v.diffuse[0] = 1.0f; v.diffuse[1] = 0.8f; v.diffuse[2] = 0.6f; v.diffuse[3] = 1.0f;
            v.uv0[0] = u; v.uv0[1] = tv;
        };
        setVert(qVerts[0], 0.0f, 0.0f, 0.0f, 0.0f);
        setVert(qVerts[1], 2.0f, 0.0f, 1.0f, 0.0f);
        setVert(qVerts[2], 0.0f, 2.0f, 0.0f, 1.0f);
        setVert(qVerts[3], 2.0f, 2.0f, 1.0f, 1.0f);
        const uint16_t stripIdx[4] = {0u, 1u, 2u, 3u};

        GrassTerrainDrawInput td{};
        td.vertices = qVerts;
        td.vertexCount = 4u;
        td.indices = stripIdx;
        td.indexCount = 4u;
        td.topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
        td.world = MakeIdentityD3DMatrix();
        td.world.m[3][0] = 10.0f; // translate +10 X
        td.hasNormal = true;

        std::vector<GrassTriangleGpu> tris;
        float totalArea = 0.0f;
        const uint32_t triCount = UnpackTerrainDrawTriangles(td, tris, totalArea);
        EXPECT(triCount == 2u && tris.size() == 2u);
        EXPECT(std::fabs(totalArea - 4.0f) < 1e-4f);
        EXPECT(std::fabs(tris[0].texels[0][0] - 10.0f) < 1e-4f); // v0.x shifted by +10
        EXPECT(std::fabs(tris[0].texels[1][2] - 1.0f) < 1e-4f);  // v0.normal.z == 1
        EXPECT(std::fabs(tris[0].texels[2][1] - 0.8f) < 1e-4f);  // v0.fow.g == 0.8
    }

    // Locate repo root containing bw_assets/terrain/grass_atlas.png relative to test exe or cwd.
    auto locateRepoAssetBaseDir = []() -> std::wstring {
        std::vector<std::filesystem::path> roots;
        wchar_t exeBuf[MAX_PATH]{};
        const DWORD exeLen = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
        if (exeLen > 0u && exeLen < MAX_PATH) {
            std::filesystem::path cur = std::filesystem::path(exeBuf).parent_path();
            for (int depth = 0; depth < 5 && !cur.empty(); ++depth) {
                roots.push_back(cur);
                const auto parent = cur.parent_path();
                if (parent == cur) break;
                cur = parent;
            }
        }
        std::error_code ec;
        const auto cwd = std::filesystem::current_path(ec);
        if (!ec && !cwd.empty()) {
            roots.push_back(cwd);
            roots.push_back(cwd / L"repos" / L"SoldiersOfAnarchy-BW");
        }
        for (const auto& candidate : roots) {
            const std::wstring dirStr = candidate.wstring();
            const std::wstring resolved = ResolveAssetPath(dirStr, kGrassAtlasAssetKey);
            if (!resolved.empty()) {
                return dirStr;
            }
        }
        return {};
    };
    const std::wstring repoAssetBaseDir = locateRepoAssetBaseDir();
    EXPECT(!repoAssetBaseDir.empty());

    // 2. Headless WARP End-to-End GPU Grass Pipeline Tests (Stage 5 & Stage 5.5).
    ResetBridgeState();

    const auto grassInitLogDir = MakeUniqueTempDir(L"grass_fl101_init");
    const auto grassInitLogPath = grassInitLogDir / L"grass_fl101_init.log";
    bw::Logger::Init(grassInitLogPath.wstring());

    IDirectDraw7* dd = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd);
    EXPECT(ddImpl != nullptr);
    if (!ddImpl) {
        bw::Logger::Shutdown();
        std::error_code ec;
        std::filesystem::remove_all(grassInitLogDir, ec);
        if (dd) dd->Release();
        return;
    }

    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);
    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
    bw::Logger::Shutdown();
    {
        const std::string initLog = ReadTextFile(grassInitLogPath);
        EXPECT(initLog.find("[ERROR]") == std::string::npos);
        EXPECT(initLog.find("D3DCompile(bw_dx7_grass.hlsl") == std::string::npos);
        EXPECT(!ContainsEmDash(initLog));
        std::error_code ec;
        std::filesystem::remove_all(grassInitLogDir, ec);
    }
    EXPECT(backend != nullptr && backend->IsInitialized());
    EXPECT(backend != nullptr && backend->GetFeatureLevel() >= D3D_FEATURE_LEVEL_10_1);
    EXPECT(backend != nullptr && backend->AreGrassShadersReady());

    constexpr uint32_t kW = 128u;
    constexpr uint32_t kH = 128u;

    IDirect3D7* d3d = nullptr;
    EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

    DDSURFACEDESC2 rtDesc{};
    rtDesc.dwSize = sizeof(rtDesc);
    rtDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    rtDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY;
    rtDesc.dwWidth = kW;
    rtDesc.dwHeight = kH;
    rtDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
    IDirectDrawSurface7* mainRtIface = nullptr;
    EXPECT(dd->CreateSurface(&rtDesc, &mainRtIface, nullptr) == kDD_OK);
    auto* mainRt = Dx7Surface::FromInterface(mainRtIface);

    DDSURFACEDESC2 zDesc{};
    zDesc.dwSize = sizeof(zDesc);
    zDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
    zDesc.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY;
    zDesc.dwWidth = kW;
    zDesc.dwHeight = kH;
    zDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::Z24X8);
    IDirectDrawSurface7* mainZIface = nullptr;
    EXPECT(dd->CreateSurface(&zDesc, &mainZIface, nullptr) == kDD_OK);
    EXPECT(mainRtIface && mainZIface && mainRtIface->AddAttachedSurface(mainZIface) == kDD_OK);

    auto makeSolidTexture = [&](uint8_t r, uint8_t g, uint8_t b) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 td{};
        td.dwSize = sizeof(td);
        td.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        td.ddsCaps.dwCaps = kDDSCAPS_TEXTURE;
        td.dwWidth = 16u;
        td.dwHeight = 16u;
        td.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* surf = nullptr;
        if (dd->CreateSurface(&td, &surf, nullptr) != kDD_OK || !surf) {
            return nullptr;
        }
        DDSURFACEDESC2 lockDesc{};
        lockDesc.dwSize = sizeof(lockDesc);
        if (surf->Lock(nullptr, &lockDesc, kDDLOCK_WAIT, nullptr) == kDD_OK && lockDesc.lpSurface) {
            // A8R8G8B8 in memory: BGRA bytes (0xAARRGGBB).
            const DWORD argb = 0xFF000000u | (static_cast<DWORD>(r) << 16u) |
                               (static_cast<DWORD>(g) << 8u) | static_cast<DWORD>(b);
            auto* dst = static_cast<uint8_t*>(lockDesc.lpSurface);
            for (uint32_t y = 0u; y < 16u; ++y) {
                auto* row = reinterpret_cast<DWORD*>(dst + static_cast<size_t>(y) * lockDesc.lPitch);
                for (uint32_t x = 0u; x < 16u; ++x) {
                    row[x] = argb;
                }
            }
            surf->Unlock(nullptr);
        }
        return surf;
    };

    // Retail base_1.png warm olive RGB (0.34, 0.34, 0.16) = (87, 87, 41) & snow (0.80, 0.82, 0.85) = (204, 209, 217).
    IDirectDrawSurface7* base1OliveTex = makeSolidTexture(87u, 87u, 41u);
    IDirectDrawSurface7* snowTex = makeSolidTexture(204u, 209u, 217u);
    EXPECT(base1OliveTex != nullptr && snowTex != nullptr);

    IDirect3DDevice7* devIface = nullptr;
    EXPECT(d3d && mainRtIface && d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRtIface, &devIface) == kD3D_OK);

    if (backend && devIface && mainRt && base1OliveTex && snowTex) {
        backend->SetAssetBaseDirOverride(true, repoAssetBaseDir);

        // 4x4 Z-up terrain grid covering [-8..+8] x [-8..+8] at z=0 with FVF 0x252.
        struct TerrainV252 {
            float x, y, z;
            float nx, ny, nz;
            DWORD diffuse;
            float u0, v0;
            float u1, v1;
        };
        static_assert(sizeof(TerrainV252) == 44, "0x252 terrain vertex stride");

        constexpr int kGridN = 4;
        std::vector<TerrainV252> gridVerts;
        std::vector<uint16_t> gridIndices;
        for (int gy = 0; gy <= kGridN; ++gy) {
            for (int gx = 0; gx <= kGridN; ++gx) {
                const float fx = static_cast<float>(gx) / static_cast<float>(kGridN);
                const float fy = static_cast<float>(gy) / static_cast<float>(kGridN);
                TerrainV252 v{};
                v.x = -8.0f + fx * 16.0f;
                v.y = -8.0f + fy * 16.0f;
                v.z = 0.0f;
                v.nx = 0.0f;
                v.ny = 0.0f;
                v.nz = 1.0f;
                v.diffuse = 0xFFFFFFFFu;
                v.u0 = fx;
                v.v0 = fy;
                v.u1 = fx;
                v.v1 = fy;
                gridVerts.push_back(v);
            }
        }
        for (int gy = 0; gy < kGridN; ++gy) {
            for (int gx = 0; gx < kGridN; ++gx) {
                const uint16_t i0 = static_cast<uint16_t>(gy * (kGridN + 1) + gx);
                const uint16_t i1 = static_cast<uint16_t>(i0 + 1u);
                const uint16_t i2 = static_cast<uint16_t>(i0 + (kGridN + 1));
                const uint16_t i3 = static_cast<uint16_t>(i2 + 1u);
                gridIndices.push_back(i0);
                gridIndices.push_back(i1);
                gridIndices.push_back(i2);
                gridIndices.push_back(i1);
                gridIndices.push_back(i3);
                gridIndices.push_back(i2);
            }
        }

        // Small shadow-casting 3D quad above corner (-5, -3, z=2.5) to exercise CSM alongside grass.
        struct CasterV112 {
            float x, y, z;
            float nx, ny, nz;
            float u, v;
        };
        const CasterV112 casterQuad[6] = {
            {-6.0f, -4.0f, 2.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
            {-4.0f, -4.0f, 2.5f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f},
            {-4.0f, -2.0f, 2.5f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f},
            {-6.0f, -4.0f, 2.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
            {-4.0f, -2.0f, 2.5f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f},
            {-6.0f, -2.0f, 2.5f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f},
        };
        // Wide overhead occluder at z=8.5 (strictly above camera z=7.5 looking downward, so invisible
        // to the camera while casting a crisp Cascade-0 shadow right over the center grass at (0,0,0)
        // along sun travel direction (0.35, 0.45, -0.82)).
        const CasterV112 overheadOccluder[6] = {
            {-7.6f, -8.7f, 8.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
            { 0.4f, -8.7f, 8.5f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f},
            { 0.4f, -0.7f, 8.5f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f},
            {-7.6f, -8.7f, 8.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
            { 0.4f, -0.7f, 8.5f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f},
            {-7.6f, -0.7f, 8.5f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f},
        };

        // Z-up RTS camera at (0, -9.5, 7.5) looking at (0, 0, 0) with up (0, 0, 1).
        auto makeLookAtZUp = [](float ex, float ey, float ez, float tx, float ty, float tz) -> D3DMATRIX {
            float zx = tx - ex, zy = ty - ey, zz = tz - ez;
            const float zInv = 1.0f / std::sqrt(zx * zx + zy * zy + zz * zz);
            zx *= zInv; zy *= zInv; zz *= zInv;

            // LH xAxis = normalize(cross(up, zAxis)), up = (0, 0, 1)
            float xx = -zy, xy = zx, xz = 0.0f;
            const float xInv = 1.0f / std::sqrt(xx * xx + xy * xy + xz * xz);
            xx *= xInv; xy *= xInv; xz *= xInv;

            // yAxis = cross(zAxis, xAxis)
            const float yx = zy * xz - zz * xy;
            const float yy = zz * xx - zx * xz;
            const float yz = zx * xy - zy * xx;

            D3DMATRIX m = MakeIdentityD3DMatrix();
            m.m[0][0] = xx; m.m[0][1] = yx; m.m[0][2] = zx; m.m[0][3] = 0.0f;
            m.m[1][0] = xy; m.m[1][1] = yy; m.m[1][2] = zy; m.m[1][3] = 0.0f;
            m.m[2][0] = xz; m.m[2][1] = yz; m.m[2][2] = zz; m.m[2][3] = 0.0f;
            m.m[3][0] = -(ex * xx + ey * xy + ez * xz);
            m.m[3][1] = -(ex * yx + ey * yy + ez * yz);
            m.m[3][2] = -(ex * zx + ey * zy + ez * zz);
            m.m[3][3] = 1.0f;
            return m;
        };

        D3DMATRIX idMat = MakeIdentityD3DMatrix();
        D3DMATRIX view = makeLookAtZUp(0.0f, -9.5f, 7.5f, 0.0f, 0.0f, 0.0f);
        D3DMATRIX proj{};
        const float yScale = 1.0f / std::tan(3.14159265f / 6.0f); // 60 deg FOV
        const float zNear = 0.5f;
        const float zFar = 100.0f;
        proj.m[0][0] = yScale;
        proj.m[1][1] = yScale;
        proj.m[2][2] = zFar / (zFar - zNear);
        proj.m[2][3] = 1.0f;
        proj.m[3][2] = (-zNear * zFar) / (zFar - zNear);
        const D3DVIEWPORT7 vp{0u, 0u, kW, kH, 0.0f, 1.0f};

        auto countDiffPixels = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int threshold) -> uint32_t {
            if (a.size() != b.size()) return 0u;
            uint32_t diff = 0u;
            for (size_t i = 0u; i + 3u < a.size(); i += 4u) {
                const int dr = std::abs(static_cast<int>(a[i + 0u]) - static_cast<int>(b[i + 0u]));
                const int dg = std::abs(static_cast<int>(a[i + 1u]) - static_cast<int>(b[i + 1u]));
                const int db = std::abs(static_cast<int>(a[i + 2u]) - static_cast<int>(b[i + 2u]));
                if (dr >= threshold || dg >= threshold || db >= threshold) {
                    ++diff;
                }
            }
            return diff;
        };

        auto renderScene = [&](
            SceneMode sceneMode,
            IDirectDrawSurface7* terrainTex,
            const ShadowsConfig& sc,
            const GraphicsConfig& gc,
            const TerrainConfig& tc,
            float simTimeSec,
            const std::vector<BwDx7GrassBender>& benders,
            bool submitDynLight,
            std::vector<uint8_t>& outRgba,
            bool useOverheadOccluder = false
        ) {
            backend->SetShadowsConfigOverride(true, sc);
            backend->SetGraphicsConfigOverride(true, gc);
            backend->SetTerrainConfigOverride(true, tc);

            SetBridgeSceneMode(static_cast<uint32_t>(sceneMode));
            SetBridgeSimTime(simTimeSec);

            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &view);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj);
            devIface->SetViewport(const_cast<D3DVIEWPORT7*>(&vp));
            devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGCOLOR, 0xFF708090u);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGTABLEMODE, kD3DFOG_EXP2);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGDENSITY, FloatToDwordBits(0.008f));
            devIface->SetRenderState(kD3DRENDERSTATE_AMBIENT, 0xFF666666u);

            D3DLIGHT7 sun{};
            sun.dltType = kD3DLIGHT_DIRECTIONAL;
            sun.dcvDiffuse = {0.85f, 0.82f, 0.74f, 1.0f};
            sun.dcvAmbient = {0.20f, 0.22f, 0.22f, 1.0f};
            sun.dvDirection = {0.35f, 0.45f, -0.82f};
            devIface->SetLight(0u, &sun);
            devIface->LightEnable(0u, TRUE);

            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF182028u, 1.0f, 0u) == kD3D_OK);

            // Terrain draw (0x252 under LandscapeTerrain pass tag).
            SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
            devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
            devIface->SetTexture(0u, terrainTex);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE);
            devIface->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE);
            devIface->SetTextureStageState(0u, kD3DTSS_COLORARG2, kD3DTA_DIFFUSE);
            devIface->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);
            EXPECT(devIface->DrawIndexedPrimitive(
                kD3DPT_TRIANGLELIST,
                0x252u,
                gridVerts.data(),
                static_cast<DWORD>(gridVerts.size()),
                gridIndices.data(),
                static_cast<DWORD>(gridIndices.size()),
                0u
            ) == kD3D_OK);

            // Optional 3D shadow caster under Default pass tag.
            SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
            devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, TRUE);
            devIface->SetTexture(0u, nullptr);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);
            const CasterV112* activeCaster = useOverheadOccluder ? overheadOccluder : casterQuad;
            EXPECT(devIface->DrawPrimitive(
                kD3DPT_TRIANGLELIST,
                0x112u,
                const_cast<CasterV112*>(activeCaster),
                6u,
                0u
            ) == kD3D_OK);

            if (submitDynLight) {
                BwDx7DynamicLight warm{};
                warm.type = kDynamicLightTypePoint;
                warm.sourceId = 5501u;
                warm.pos[0] = 2.0f;
                warm.pos[1] = 0.0f;
                warm.pos[2] = 1.5f;
                warm.radius = 6.0f;
                warm.color[0] = 1.0f;
                warm.color[1] = 0.55f;
                warm.color[2] = 0.15f;
                warm.intensity = 1.4f;
                SubmitBridgeLight(&warm);
            }
            if (!benders.empty()) {
                SubmitBridgeGrassBenders(benders.data(), static_cast<uint32_t>(benders.size()));
            }

            MarkBridgeWorldGeometryEnd();
            MarkBridgeWorldEnd();
            EXPECT(devIface->EndScene() == kD3D_OK);

            uint32_t rw = 0u, rh = 0u;
            EXPECT(backend->ReadbackTexture2D(mainRt->GetGpuTexture(), 0u, outRgba, rw, rh));
            EXPECT(rw == kW && rh == kH);
        };

        // --- WARP Test 1: Lush Mission Grass on retail base_1 olive + full pipeline (CSM+Lights+SSAO+FXAA) ---
        {
            ShadowsConfig scFull{};
            scFull.enabled = true;
            scFull.resolution = 1024u;
            GraphicsConfig gcFull{};
            gcFull.ssao = true;
            gcFull.ssaoStrength = 0.55f;
            gcFull.fxaa = true;
            gcFull.dynamicLights = true;
            gcFull.dynamicLightIntensity = 1.0f;
            gcFull.adaptiveFog = true;

            TerrainConfig tcOff{};
            tcOff.microDetail = false;
            tcOff.grassQuality = 0u;
            tcOff.grassHeight = 0.40f;

            TerrainConfig tcHigh = tcOff;
            tcHigh.grassQuality = 3u;
            tcHigh.grassHeight = 0.40f;

            const uint64_t passesBefore = backend->GetStats().grassPassesRendered;
            std::vector<uint8_t> imgNoGrass, imgGrass;
            renderScene(SceneMode::Mission, base1OliveTex, scFull, gcFull, tcOff, 0.0f, {}, true, imgNoGrass);
            EXPECT(backend->GetStats().grassPassesRendered == passesBefore);

            renderScene(SceneMode::Mission, base1OliveTex, scFull, gcFull, tcHigh, 0.0f, {}, true, imgGrass);
            EXPECT(backend->GetStats().grassPassesRendered == passesBefore + 1u);
            EXPECT(backend->GetStats().grassTuftsSubmitted > 0u);
            EXPECT(countDiffPixels(imgNoGrass, imgGrass, 6) > 200u);

            // Confirm Dx7GrassPass loaded the real 1024x1024 botanical atlas via Dx7AssetManager
            // with preserveAlphaCoverage=true and full mip chain (11 mips).
            {
                TextureLoadOptions expectedOpts{};
                expectedOpts.srgb = false;
                expectedOpts.generateMips = true;
                expectedOpts.preserveAlphaCoverage = true;
                expectedOpts.alphaCoverageRef = kGrassAlphaCutoutRef;
                uint32_t aw = 0u, ah = 0u, aMips = 0u;
                DXGI_FORMAT aFmt = DXGI_FORMAT_UNKNOWN;
                EXPECT(backend->GetAssetManager().TryGetTextureInfo(
                    repoAssetBaseDir, kGrassAtlasAssetKey, expectedOpts, aw, ah, aMips, aFmt
                ));
                EXPECT(aw == 1024u && ah == 1024u && aMips == 11u && aFmt == DXGI_FORMAT_R8G8B8A8_UNORM);
            }

            // Verify real botanical atlas renders visibly differently from BOTH GrassQuality=0
            // AND the procedural cutout fallback (when bw_assets/terrain/grass_atlas is absent).
            {
                ShadowsConfig scNoCsm{};
                scNoCsm.enabled = false;
                GraphicsConfig gcPlain{};
                gcPlain.ssao = false;
                gcPlain.fxaa = false;
                gcPlain.dynamicLights = false;
                gcPlain.adaptiveFog = false;

                const auto emptyAssetDir = MakeUniqueTempDir(L"grass_no_atlas");
                std::vector<uint8_t> imgOffPlain, imgAtlasPlain, imgFallbackPlain;

                backend->SetAssetBaseDirOverride(true, repoAssetBaseDir);
                renderScene(SceneMode::Mission, base1OliveTex, scNoCsm, gcPlain, tcOff, 0.0f, {}, false, imgOffPlain);
                renderScene(SceneMode::Mission, base1OliveTex, scNoCsm, gcPlain, tcHigh, 0.0f, {}, false, imgAtlasPlain);

                backend->SetAssetBaseDirOverride(true, emptyAssetDir.wstring());
                renderScene(SceneMode::Mission, base1OliveTex, scNoCsm, gcPlain, tcHigh, 0.0f, {}, false, imgFallbackPlain);

                EXPECT(countDiffPixels(imgOffPlain, imgAtlasPlain, 6) > 250u);
                EXPECT(countDiffPixels(imgOffPlain, imgFallbackPlain, 6) > 200u);
                EXPECT(countDiffPixels(imgAtlasPlain, imgFallbackPlain, 6) > 200u);

                backend->SetAssetBaseDirOverride(true, repoAssetBaseDir);
                std::error_code ec;
                std::filesystem::remove_all(emptyAssetDir, ec);
            }

            // Verify recording arms solely on terrainCfg.grassQuality > 0 (Shadows/SSAO/FXAA/Lights all OFF).
            ShadowsConfig scOff{};
            scOff.enabled = false;
            GraphicsConfig gcOff{};
            gcOff.ssao = false;
            gcOff.fxaa = false;
            gcOff.dynamicLights = false;
            gcOff.adaptiveFog = false;

            const uint64_t passesSoloBefore = backend->GetStats().grassPassesRendered;
            std::vector<uint8_t> imgSoloOff, imgSoloOn;
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcOff, 0.0f, {}, false, imgSoloOff);
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcHigh, 0.0f, {}, false, imgSoloOn);
            EXPECT(backend->GetStats().grassPassesRendered == passesSoloBefore + 1u);
            EXPECT(countDiffPixels(imgSoloOff, imgSoloOn, 6) > 200u);
        }

        // --- WARP Test 2: Exclusions (Snow V>0.6 S<0.08, SceneMode::Bunker, vanillaOverride / F9) ---
        {
            ShadowsConfig scOff{};
            scOff.enabled = false;
            GraphicsConfig gcOff{};
            gcOff.ssao = false;
            gcOff.fxaa = false;
            gcOff.dynamicLights = false;
            gcOff.adaptiveFog = false;

            TerrainConfig tcOff{};
            tcOff.microDetail = false;
            tcOff.grassQuality = 0u;
            TerrainConfig tcHigh = tcOff;
            tcHigh.grassQuality = 3u;
            tcHigh.grassHeight = 0.40f;

            // 2A: Snow exclusion (RGB 0.80/0.82/0.85 -> V=0.85, S=0.059) must render zero grass pixels.
            std::vector<uint8_t> imgSnowOff, imgSnowOn;
            renderScene(SceneMode::Mission, snowTex, scOff, gcOff, tcOff, 0.0f, {}, false, imgSnowOff);
            renderScene(SceneMode::Mission, snowTex, scOff, gcOff, tcHigh, 0.0f, {}, false, imgSnowOn);
            EXPECT(countDiffPixels(imgSnowOff, imgSnowOn, 1) == 0u);

            // 2B: Bunker scene mode must skip grass completely.
            const uint64_t passesBunkerBefore = backend->GetStats().grassPassesRendered;
            std::vector<uint8_t> imgBunkerOff, imgBunkerOn;
            renderScene(SceneMode::Bunker, base1OliveTex, scOff, gcOff, tcOff, 0.0f, {}, false, imgBunkerOff);
            renderScene(SceneMode::Bunker, base1OliveTex, scOff, gcOff, tcHigh, 0.0f, {}, false, imgBunkerOn);
            EXPECT(backend->GetStats().grassPassesRendered == passesBunkerBefore);
            EXPECT(countDiffPixels(imgBunkerOff, imgBunkerOn, 1) == 0u);

#ifdef BW_ENABLE_CAPTURE_AB
            // 2C: vanillaOverride (F9 live Vanilla preview & Pass A) must skip grass completely.
            Dx7CaptureConfig capCfg{};
            capCfg.enabled = true;
            backend->SetCaptureConfigOverride(true, capCfg);
            Dx7CaptureController& capCtrl = backend->GetCaptureController();
            capCtrl.SetLiveVanillaPreview(true);

            const uint64_t passesVanBefore = backend->GetStats().grassPassesRendered;
            std::vector<uint8_t> imgVanOff, imgVanOn;
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcOff, 0.0f, {}, false, imgVanOff);
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcHigh, 0.0f, {}, false, imgVanOn);
            EXPECT(backend->GetStats().grassPassesRendered == passesVanBefore);
            EXPECT(countDiffPixels(imgVanOff, imgVanOn, 1) == 0u);

            capCtrl.SetLiveVanillaPreview(false);
            backend->SetCaptureConfigOverride(false, Dx7CaptureConfig{});
#endif
        }

        // --- WARP Test 3: Parameterization (GrassHeight), Wind (simTimeSec), Interactive Bending ---
        {
            ShadowsConfig scOff{};
            scOff.enabled = false;
            GraphicsConfig gcOff{};
            gcOff.ssao = false;
            gcOff.fxaa = false;
            gcOff.dynamicLights = false;
            gcOff.adaptiveFog = false;

            // 3A: GrassHeight=0.80 vs GrassHeight=0.25 visibly alters rendered pixels.
            TerrainConfig tcShort{};
            tcShort.microDetail = false;
            tcShort.grassQuality = 3u;
            tcShort.grassHeight = 0.25f;
            tcShort.grassWind = 1.5f;
            tcShort.grassInteractive = true;

            TerrainConfig tcTall = tcShort;
            tcTall.grassHeight = 0.80f;

            std::vector<uint8_t> imgShort, imgTall;
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcShort, 0.0f, {}, false, imgShort);
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcTall, 0.0f, {}, false, imgTall);
            EXPECT(countDiffPixels(imgShort, imgTall, 6) > 100u);

            // 3B: simTimeSec=0.0 is deterministic; advancing simTimeSec to 1.5 with GrassWind=1.5 visibly shifts pixels.
            TerrainConfig tcWind = tcShort;
            tcWind.grassHeight = 0.55f;
            tcWind.grassWind = 1.5f;

            std::vector<uint8_t> imgT0a, imgT0b, imgT15;
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcWind, 0.0f, {}, false, imgT0a);
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcWind, 0.0f, {}, false, imgT0b);
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcWind, 1.5f, {}, false, imgT15);
            EXPECT(countDiffPixels(imgT0a, imgT0b, 1) == 0u);
            EXPECT(countDiffPixels(imgT0a, imgT15, 6) > 100u);

            // 3C: Submitting a BwDx7GrassBender at tile center visibly alters grass pixels vs no bender.
            BwDx7GrassBender centerVehicle{};
            centerVehicle.pos[0] = 0.0f;
            centerVehicle.pos[1] = 0.0f;
            centerVehicle.pos[2] = 0.0f;
            centerVehicle.radius = 3.5f;
            centerVehicle.strength = 1.2f;
            centerVehicle.flags = kGrassBenderFlagVehicle;

            std::vector<uint8_t> imgWithBender, imgInteractiveOff;
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcWind, 0.0f, {centerVehicle}, false, imgWithBender);
            EXPECT(countDiffPixels(imgT0a, imgWithBender, 6) > 50u);

            TerrainConfig tcNoInt = tcWind;
            tcNoInt.grassInteractive = false;
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcNoInt, 0.0f, {centerVehicle}, false, imgInteractiveOff);
            EXPECT(countDiffPixels(imgT0a, imgInteractiveOff, 1) == 0u);
        }

        // --- WARP Test 4: FL 10_1+ CSM Shadow Darkening on Grass Under Overhead Occluder ---
        {
            ShadowsConfig scOff{};
            scOff.enabled = false;
            ShadowsConfig scCsm{};
            scCsm.enabled = true;
            scCsm.resolution = 1024u;
            scCsm.strength = 0.85f;
            GraphicsConfig gcOff{};
            gcOff.ssao = false;
            gcOff.fxaa = false;
            gcOff.dynamicLights = false;
            gcOff.adaptiveFog = false;

            TerrainConfig tcOff{};
            tcOff.microDetail = false;
            tcOff.grassQuality = 0u;
            TerrainConfig tcDense = tcOff;
            tcDense.grassQuality = 3u;
            tcDense.grassHeight = 0.65f;
            tcDense.grassDensity = 2.0f;

            std::vector<uint8_t> imgTerrainNoCsm, imgGrassNoCsm, imgTerrainCsm, imgGrassCsm;
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcOff,   0.0f, {}, false, imgTerrainNoCsm, true);
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcDense, 0.0f, {}, false, imgGrassNoCsm,   true);
            renderScene(SceneMode::Mission, base1OliveTex, scCsm, gcOff, tcOff,   0.0f, {}, false, imgTerrainCsm,   true);
            renderScene(SceneMode::Mission, base1OliveTex, scCsm, gcOff, tcDense, 0.0f, {}, false, imgGrassCsm,     true);

            // Inspect grass blade pixels (pixels where grass visibly overwrote unshadowed terrain)
            // inside the shadowed center region [32..96) x [32..96).
            uint32_t grassPixelsInShadowBox = 0u;
            uint32_t darkenedGrassPixels = 0u;
            double lumNoCsmSum = 0.0;
            double lumWithCsmSum = 0.0;
            for (uint32_t y = 32u; y < 96u; ++y) {
                for (uint32_t x = 32u; x < 96u; ++x) {
                    const size_t off = (static_cast<size_t>(y) * kW + x) * 4u;
                    const int dR = std::abs(static_cast<int>(imgGrassNoCsm[off + 0u]) - static_cast<int>(imgTerrainNoCsm[off + 0u]));
                    const int dG = std::abs(static_cast<int>(imgGrassNoCsm[off + 1u]) - static_cast<int>(imgTerrainNoCsm[off + 1u]));
                    const int dB = std::abs(static_cast<int>(imgGrassNoCsm[off + 2u]) - static_cast<int>(imgTerrainNoCsm[off + 2u]));
                    if (dR >= 8 || dG >= 8 || dB >= 8) {
                        ++grassPixelsInShadowBox;
                        const double lumOff = 0.299 * imgGrassNoCsm[off + 0u] + 0.587 * imgGrassNoCsm[off + 1u] + 0.114 * imgGrassNoCsm[off + 2u];
                        const double lumOn  = 0.299 * imgGrassCsm[off + 0u]   + 0.587 * imgGrassCsm[off + 1u]   + 0.114 * imgGrassCsm[off + 2u];
                        lumNoCsmSum += lumOff;
                        lumWithCsmSum += lumOn;
                        if (lumOn + 6.0 < lumOff) {
                            ++darkenedGrassPixels;
                        }
                    }
                }
            }
            EXPECT(grassPixelsInShadowBox > 200u);
            EXPECT(darkenedGrassPixels > 150u);
            if (grassPixelsInShadowBox > 0u) {
                const double meanDrop = (lumNoCsmSum - lumWithCsmSum) / static_cast<double>(grassPixelsInShadowBox);
                EXPECT(meanDrop > 10.0);
            }
            // Grass must still visibly render over shadowed terrain (not disappear under CSM).
            EXPECT(countDiffPixels(imgTerrainCsm, imgGrassCsm, 4) > 150u);
        }

        // --- WARP Test 5: 2x Near-Camera Density (dist ~ 8 m vs dist ~ 38 m, matched screen footprint) ---
        {
            ShadowsConfig scOff{};
            scOff.enabled = false;
            GraphicsConfig gcOff{};
            gcOff.ssao = false;
            gcOff.fxaa = false;
            gcOff.dynamicLights = false;
            gcOff.adaptiveFog = false;

            TerrainConfig tcOff{};
            tcOff.microDetail = false;
            tcOff.grassQuality = 0u;
            tcOff.grassDistance = 75.0f;

            TerrainConfig tcNearTest = tcOff;
            tcNearTest.grassQuality = 3u;
            tcNearTest.grassHeight = 0.40f;
            tcNearTest.grassDensity = 1.0f;
            tcNearTest.grassDistance = 75.0f;

            const D3DMATRIX savedView = view;
            const D3DMATRIX savedProj = proj;

            // Near camera at (0, -8.0, 6.0) -> XY dist ~ 8 m (nearBoostThin = 1.0).
            view = makeLookAtZUp(0.0f, -8.0f, 6.0f, 0.0f, 0.0f, 0.0f);
            proj = {};
            proj.m[0][0] = yScale;
            proj.m[1][1] = yScale;
            proj.m[2][2] = zFar / (zFar - zNear);
            proj.m[2][3] = 1.0f;
            proj.m[3][2] = (-zNear * zFar) / (zFar - zNear);

            std::vector<uint8_t> imgNearOff, imgNearOn;
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcOff,      0.0f, {}, false, imgNearOff);
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcNearTest, 0.0f, {}, false, imgNearOn);

            // Far-mid camera at (0, -38.0, 28.5) -> XY dist ~ 38 m (same 36.87 deg viewing angle;
            // zoom projection by 38/8 so the terrain tile occupies the identical screen footprint
            // and heightFade remains 1.0, isolating nearBoostThin = lerp(1.0, 0.5, smoothstep(22,42,dist))).
            view = makeLookAtZUp(0.0f, -38.0f, 28.5f, 0.0f, 0.0f, 0.0f);
            proj = {};
            const float yScaleMid = yScale * (38.0f / 8.0f);
            proj.m[0][0] = yScaleMid;
            proj.m[1][1] = yScaleMid;
            proj.m[2][2] = zFar / (zFar - zNear);
            proj.m[2][3] = 1.0f;
            proj.m[3][2] = (-zNear * zFar) / (zFar - zNear);

            std::vector<uint8_t> imgMidOff, imgMidOn;
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcOff,      0.0f, {}, false, imgMidOff);
            renderScene(SceneMode::Mission, base1OliveTex, scOff, gcOff, tcNearTest, 0.0f, {}, false, imgMidOn);

            view = savedView;
            proj = savedProj;

            const uint32_t nearCoverage = countDiffPixels(imgNearOff, imgNearOn, 6);
            const uint32_t midCoverage  = countDiffPixels(imgMidOff, imgMidOn, 6);
            EXPECT(midCoverage > 150u);
            EXPECT(nearCoverage > midCoverage + 200u);
        }

        backend->SetAssetBaseDirOverride(false, L"");
        backend->SetShadowsConfigOverride(false, ShadowsConfig{});
        backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
        backend->SetTerrainConfigOverride(false, TerrainConfig{});
    }

    if (devIface) devIface->Release();
    if (base1OliveTex) base1OliveTex->Release();
    if (snowTex) snowTex->Release();
    if (mainZIface) mainZIface->Release();
    if (mainRtIface) mainRtIface->Release();
    if (d3d) d3d->Release();
    if (backend) {
        backend->Shutdown();
        EXPECT(backend->GetLastShutdownDeviceRefCount() == 0u);
    }
    dd->Release();
    ResetBridgeState();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);

    // 3. Headless WARP Feature Level 10_0 (ps_4_0 + BW_NO_TEX2DARRAY_CMP) Init & Rendering Test (S5-04 f1).
    {
        ResetBridgeState();
        const auto fl100LogDir = MakeUniqueTempDir(L"grass_fl100_init");
        const auto fl100LogPath = fl100LogDir / L"grass_fl100_init.log";
        bw::Logger::Init(fl100LogPath.wstring());

        IDirectDraw7* dd100 = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd100), kIID_IDirectDraw7, nullptr) == kDD_OK);
        auto* dd100Impl = static_cast<Dx7DirectDraw*>(dd100);
        EXPECT(dd100Impl != nullptr);
        if (dd100Impl) {
            D3D11BackendOptions opts100{};
            opts100.forceWarp = true;
            opts100.overrideVSync = true;
            opts100.vsyncValue = false;
            opts100.forceFeatureLevel100 = true;
            dd100Impl->ConfigureD3D11Backend(opts100);

            D3D11Backend* be100 = dd100Impl->EnsureD3D11Backend();
            bw::Logger::Shutdown();
            {
                const std::string log100 = ReadTextFile(fl100LogPath);
                EXPECT(log100.find("[ERROR]") == std::string::npos);
                EXPECT(log100.find("D3DCompile(bw_dx7_grass.hlsl") == std::string::npos);
                EXPECT(log100.find("featureLevel=10.0") != std::string::npos);
                EXPECT(!ContainsEmDash(log100));
                std::error_code ec;
                std::filesystem::remove_all(fl100LogDir, ec);
            }

            EXPECT(be100 != nullptr && be100->IsInitialized());
            EXPECT(be100 != nullptr && be100->GetFeatureLevel() == D3D_FEATURE_LEVEL_10_0);
            EXPECT(be100 != nullptr && be100->AreFfpShadersReady());
            EXPECT(be100 != nullptr && be100->AreGrassShadersReady());

            IDirect3D7* d3d100 = nullptr;
            EXPECT(dd100->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d100)) == kDD_OK);

            IDirectDrawSurface7* rt100Iface = nullptr;
            IDirectDrawSurface7* z100Iface = nullptr;
            EXPECT(dd100->CreateSurface(&rtDesc, &rt100Iface, nullptr) == kDD_OK);
            EXPECT(dd100->CreateSurface(&zDesc, &z100Iface, nullptr) == kDD_OK);
            EXPECT(rt100Iface && z100Iface && rt100Iface->AddAttachedSurface(z100Iface) == kDD_OK);
            auto* rt100 = Dx7Surface::FromInterface(rt100Iface);

            // Olive terrain texture (87, 87, 41) for FL 10_0 device.
            DDSURFACEDESC2 td100{};
            td100.dwSize = sizeof(td100);
            td100.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
            td100.ddsCaps.dwCaps = kDDSCAPS_TEXTURE;
            td100.dwWidth = 16u;
            td100.dwHeight = 16u;
            td100.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
            IDirectDrawSurface7* olive100 = nullptr;
            EXPECT(dd100->CreateSurface(&td100, &olive100, nullptr) == kDD_OK);
            if (olive100) {
                DDSURFACEDESC2 ld{};
                ld.dwSize = sizeof(ld);
                if (olive100->Lock(nullptr, &ld, kDDLOCK_WAIT, nullptr) == kDD_OK && ld.lpSurface) {
                    const DWORD argb = 0xFF000000u | (87u << 16u) | (87u << 8u) | 41u;
                    auto* dst = static_cast<uint8_t*>(ld.lpSurface);
                    for (uint32_t y = 0u; y < 16u; ++y) {
                        auto* row = reinterpret_cast<DWORD*>(dst + static_cast<size_t>(y) * ld.lPitch);
                        for (uint32_t x = 0u; x < 16u; ++x) {
                            row[x] = argb;
                        }
                    }
                    olive100->Unlock(nullptr);
                }
            }

            IDirect3DDevice7* dev100 = nullptr;
            EXPECT(d3d100 && rt100Iface &&
                   d3d100->CreateDevice(kIID_IDirect3DTnLHalDevice, rt100Iface, &dev100) == kD3D_OK);

            if (be100 && dev100 && rt100 && olive100) {
                be100->SetAssetBaseDirOverride(true, repoAssetBaseDir);

                struct TerrainV252 {
                    float x, y, z;
                    float nx, ny, nz;
                    DWORD diffuse;
                    float u0, v0;
                    float u1, v1;
                };
                std::vector<TerrainV252> verts100;
                std::vector<uint16_t> idxs100;
                for (int gy = 0; gy <= 4; ++gy) {
                    for (int gx = 0; gx <= 4; ++gx) {
                        const float fx = static_cast<float>(gx) / 4.0f;
                        const float fy = static_cast<float>(gy) / 4.0f;
                        TerrainV252 v{};
                        v.x = -8.0f + fx * 16.0f;
                        v.y = -8.0f + fy * 16.0f;
                        v.z = 0.0f;
                        v.nx = 0.0f; v.ny = 0.0f; v.nz = 1.0f;
                        v.diffuse = 0xFFFFFFFFu;
                        v.u0 = fx; v.v0 = fy;
                        v.u1 = fx; v.v1 = fy;
                        verts100.push_back(v);
                    }
                }
                for (int gy = 0; gy < 4; ++gy) {
                    for (int gx = 0; gx < 4; ++gx) {
                        const uint16_t i0 = static_cast<uint16_t>(gy * 5 + gx);
                        const uint16_t i1 = static_cast<uint16_t>(i0 + 1u);
                        const uint16_t i2 = static_cast<uint16_t>(i0 + 5u);
                        const uint16_t i3 = static_cast<uint16_t>(i2 + 1u);
                        idxs100.push_back(i0); idxs100.push_back(i1); idxs100.push_back(i2);
                        idxs100.push_back(i1); idxs100.push_back(i3); idxs100.push_back(i2);
                    }
                }
                struct CasterV112 {
                    float x, y, z;
                    float nx, ny, nz;
                    float u, v;
                };
                const CasterV112 occluder100[6] = {
                    {-7.6f, -8.7f, 8.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
                    { 0.4f, -8.7f, 8.5f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f},
                    { 0.4f, -0.7f, 8.5f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f},
                    {-7.6f, -8.7f, 8.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
                    { 0.4f, -0.7f, 8.5f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f},
                    {-7.6f, -0.7f, 8.5f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f},
                };

                D3DMATRIX idMat = MakeIdentityD3DMatrix();
                float zx = 0.0f, zy = 9.5f, zz = -7.5f;
                const float zInv = 1.0f / std::sqrt(zx * zx + zy * zy + zz * zz);
                zx *= zInv; zy *= zInv; zz *= zInv;
                float xx = -zy, xy = zx, xz = 0.0f;
                const float xInv = 1.0f / std::sqrt(xx * xx + xy * xy + xz * xz);
                xx *= xInv; xy *= xInv; xz *= xInv;
                const float yx = zy * xz - zz * xy;
                const float yy = zz * xx - zx * xz;
                const float yz = zx * xy - zy * xx;
                D3DMATRIX view100 = MakeIdentityD3DMatrix();
                view100.m[0][0] = xx; view100.m[0][1] = yx; view100.m[0][2] = zx;
                view100.m[1][0] = xy; view100.m[1][1] = yy; view100.m[1][2] = zy;
                view100.m[2][0] = xz; view100.m[2][1] = yz; view100.m[2][2] = zz;
                view100.m[3][0] = -(0.0f * xx - 9.5f * xy + 7.5f * xz);
                view100.m[3][1] = -(0.0f * yx - 9.5f * yy + 7.5f * yz);
                view100.m[3][2] = -(0.0f * zx - 9.5f * zy + 7.5f * zz);
                D3DMATRIX proj100{};
                const float yScale = 1.0f / std::tan(3.14159265f / 6.0f);
                proj100.m[0][0] = yScale;
                proj100.m[1][1] = yScale;
                proj100.m[2][2] = 100.0f / (100.0f - 0.5f);
                proj100.m[2][3] = 1.0f;
                proj100.m[3][2] = (-0.5f * 100.0f) / (100.0f - 0.5f);
                const D3DVIEWPORT7 vp100{0u, 0u, kW, kH, 0.0f, 1.0f};

                auto render100 = [&](bool csmOn, uint32_t grassQ, std::vector<uint8_t>& outRgba) {
                    ShadowsConfig sc{};
                    sc.enabled = csmOn;
                    sc.resolution = 1024u;
                    sc.strength = 0.85f;
                    GraphicsConfig gc{};
                    gc.ssao = false;
                    gc.fxaa = false;
                    gc.dynamicLights = false;
                    gc.adaptiveFog = false;
                    TerrainConfig tc{};
                    tc.microDetail = false;
                    tc.grassQuality = grassQ;
                    tc.grassHeight = 0.55f;
                    tc.grassDensity = 1.5f;

                    be100->SetShadowsConfigOverride(true, sc);
                    be100->SetGraphicsConfigOverride(true, gc);
                    be100->SetTerrainConfigOverride(true, tc);
                    SetBridgeSceneMode(static_cast<uint32_t>(SceneMode::Mission));
                    SetBridgeSimTime(0.0f);

                    dev100->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
                    dev100->SetTransform(kD3DTRANSFORMSTATE_VIEW, &view100);
                    dev100->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj100);
                    dev100->SetViewport(const_cast<D3DVIEWPORT7*>(&vp100));
                    dev100->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
                    dev100->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
                    dev100->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
                    dev100->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
                    dev100->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE);
                    dev100->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
                    dev100->SetRenderState(kD3DRENDERSTATE_AMBIENT, 0xFF666666u);

                    D3DLIGHT7 sun{};
                    sun.dltType = kD3DLIGHT_DIRECTIONAL;
                    sun.dcvDiffuse = {0.85f, 0.82f, 0.74f, 1.0f};
                    sun.dcvAmbient = {0.20f, 0.22f, 0.22f, 1.0f};
                    sun.dvDirection = {0.35f, 0.45f, -0.82f};
                    dev100->SetLight(0u, &sun);
                    dev100->LightEnable(0u, TRUE);

                    EXPECT(dev100->BeginScene() == kD3D_OK);
                    EXPECT(dev100->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF182028u, 1.0f, 0u) == kD3D_OK);

                    SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
                    dev100->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
                    dev100->SetTexture(0u, olive100);
                    dev100->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE);
                    dev100->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE);
                    dev100->SetTextureStageState(0u, kD3DTSS_COLORARG2, kD3DTA_DIFFUSE);
                    dev100->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);
                    EXPECT(dev100->DrawIndexedPrimitive(
                        kD3DPT_TRIANGLELIST,
                        0x252u,
                        verts100.data(),
                        static_cast<DWORD>(verts100.size()),
                        idxs100.data(),
                        static_cast<DWORD>(idxs100.size()),
                        0u
                    ) == kD3D_OK);

                    SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
                    dev100->SetRenderState(kD3DRENDERSTATE_LIGHTING, TRUE);
                    dev100->SetTexture(0u, nullptr);
                    dev100->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);
                    EXPECT(dev100->DrawPrimitive(
                        kD3DPT_TRIANGLELIST,
                        0x112u,
                        const_cast<CasterV112*>(occluder100),
                        6u,
                        0u
                    ) == kD3D_OK);

                    MarkBridgeWorldGeometryEnd();
                    MarkBridgeWorldEnd();
                    EXPECT(dev100->EndScene() == kD3D_OK);

                    uint32_t rw = 0u, rh = 0u;
                    EXPECT(be100->ReadbackTexture2D(rt100->GetGpuTexture(), 0u, outRgba, rw, rh));
                    EXPECT(rw == kW && rh == kH);
                };

                const uint64_t passes100Before = be100->GetStats().grassPassesRendered;
                std::vector<uint8_t> img100NoGrass, img100GrassNoCsm, img100GrassCsm;
                render100(true,  0u, img100NoGrass);
                render100(false, 3u, img100GrassNoCsm);
                render100(true,  3u, img100GrassCsm);

                EXPECT(be100->GetStats().grassPassesRendered == passes100Before + 2u);
                EXPECT(be100->GetStats().grassTuftsSubmitted > 0u);

                auto countDiff = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int threshold) -> uint32_t {
                    if (a.size() != b.size()) return 0u;
                    uint32_t diff = 0u;
                    for (size_t i = 0u; i + 3u < a.size(); i += 4u) {
                        if (std::abs(static_cast<int>(a[i + 0u]) - static_cast<int>(b[i + 0u])) >= threshold ||
                            std::abs(static_cast<int>(a[i + 1u]) - static_cast<int>(b[i + 1u])) >= threshold ||
                            std::abs(static_cast<int>(a[i + 2u]) - static_cast<int>(b[i + 2u])) >= threshold) {
                            ++diff;
                        }
                    }
                    return diff;
                };
                // FL 10_0 ps_4_0 grass renders visibly onto olive terrain and gracefully returns
                // csmVis=1.0f under BW_NO_TEX2DARRAY_CMP without artifacts or darkening glitches.
                EXPECT(countDiff(img100NoGrass, img100GrassCsm, 6) > 200u);
                EXPECT(countDiff(img100GrassNoCsm, img100GrassCsm, 2) == 0u);

                be100->SetAssetBaseDirOverride(false, L"");
                be100->SetShadowsConfigOverride(false, ShadowsConfig{});
                be100->SetGraphicsConfigOverride(false, GraphicsConfig{});
                be100->SetTerrainConfigOverride(false, TerrainConfig{});
            }

            if (dev100) dev100->Release();
            if (olive100) olive100->Release();
            if (z100Iface) z100Iface->Release();
            if (rt100Iface) rt100Iface->Release();
            if (d3d100) d3d100->Release();
            if (be100) {
                be100->Shutdown();
                EXPECT(be100->GetLastShutdownDeviceRefCount() == 0u);
            }
            dd100->Release();
        } else {
            bw::Logger::Shutdown();
            std::error_code ec;
            std::filesystem::remove_all(fl100LogDir, ec);
        }
        ResetBridgeState();
        EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineSurf);
        EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Isolated Windows SDK <ddraw.h> / <d3d.h> Exact Numeric ABI Cross-Check (P0-03)
// Included strictly outside any `using namespace bw::dx7;` to avoid type collisions.
// ---------------------------------------------------------------------------

#ifndef DIRECT3D_VERSION
#define DIRECT3D_VERSION 0x0700
#endif

#pragma warning(push)
#pragma warning(disable : 4201)
#include <ddraw.h>
#include <d3d.h>
#pragma warning(pop)

namespace {

void TestWindowsSdkDx7AbiCrossCheck() {
    // Bit depth flags (P0-01)
    EXPECT(bw::dx7::kDDBD_8 == static_cast<DWORD>(DDBD_8));
    EXPECT(bw::dx7::kDDBD_16 == static_cast<DWORD>(DDBD_16));
    EXPECT(bw::dx7::kDDBD_24 == static_cast<DWORD>(DDBD_24));
    EXPECT(bw::dx7::kDDBD_32 == static_cast<DWORD>(DDBD_32));

    // DDCAPS_* (P0-03)
    EXPECT(bw::dx7::kDDCAPS_3D == static_cast<DWORD>(DDCAPS_3D));
    EXPECT(bw::dx7::kDDCAPS_BLT == static_cast<DWORD>(DDCAPS_BLT));
    EXPECT(bw::dx7::kDDCAPS_BLTCOLORFILL == static_cast<DWORD>(DDCAPS_BLTCOLORFILL));
    EXPECT(bw::dx7::kDDCAPS_BLTDEPTHFILL == static_cast<DWORD>(DDCAPS_BLTDEPTHFILL));
    EXPECT(bw::dx7::kDDCAPS_BLTSTRETCH == static_cast<DWORD>(DDCAPS_BLTSTRETCH));
    EXPECT(bw::dx7::kDDCAPS_COLORKEY == static_cast<DWORD>(DDCAPS_COLORKEY));
    EXPECT(bw::dx7::kDDCAPS_GDI == static_cast<DWORD>(DDCAPS_GDI));
    EXPECT(bw::dx7::kDDCAPS_PALETTE == static_cast<DWORD>(DDCAPS_PALETTE));
    EXPECT(bw::dx7::kDDCAPS_ZBLTS == static_cast<DWORD>(DDCAPS_ZBLTS));
    EXPECT(bw::dx7::kDDCAPS_CANBLTSYSMEM == static_cast<DWORD>(DDCAPS_CANBLTSYSMEM));

    // DDCAPS2_* (P0-03)
    EXPECT(bw::dx7::kDDCAPS2_CERTIFIED == static_cast<DWORD>(DDCAPS2_CERTIFIED));
    EXPECT(bw::dx7::kDDCAPS2_NONLOCALVIDMEM == static_cast<DWORD>(DDCAPS2_NONLOCALVIDMEM));
    EXPECT(bw::dx7::kDDCAPS2_WIDESURFACES == static_cast<DWORD>(DDCAPS2_WIDESURFACES));
    EXPECT(bw::dx7::kDDCAPS2_COPYFOURCC == static_cast<DWORD>(DDCAPS2_COPYFOURCC));
    EXPECT(bw::dx7::kDDCAPS2_CANRENDERWINDOWED == static_cast<DWORD>(DDCAPS2_CANRENDERWINDOWED));

    // DDCKEYCAPS_* & DDFXCAPS_* (P0-03)
    EXPECT(bw::dx7::kDDCKEYCAPS_DESTBLT == static_cast<DWORD>(DDCKEYCAPS_DESTBLT));
    EXPECT(bw::dx7::kDDCKEYCAPS_SRCBLT == static_cast<DWORD>(DDCKEYCAPS_SRCBLT));
    EXPECT(bw::dx7::kDDFXCAPS_BLTALPHA == static_cast<DWORD>(DDFXCAPS_BLTALPHA));
    EXPECT(bw::dx7::kDDFXCAPS_BLTMIRRORLEFTRIGHT == static_cast<DWORD>(DDFXCAPS_BLTMIRRORLEFTRIGHT));
    EXPECT(bw::dx7::kDDFXCAPS_BLTMIRRORUPDOWN == static_cast<DWORD>(DDFXCAPS_BLTMIRRORUPDOWN));
    EXPECT(bw::dx7::kDDFXCAPS_BLTSHRINKX == static_cast<DWORD>(DDFXCAPS_BLTSHRINKX));
    EXPECT(bw::dx7::kDDFXCAPS_BLTSHRINKY == static_cast<DWORD>(DDFXCAPS_BLTSHRINKY));
    EXPECT(bw::dx7::kDDFXCAPS_BLTSTRETCHX == static_cast<DWORD>(DDFXCAPS_BLTSTRETCHX));
    EXPECT(bw::dx7::kDDFXCAPS_BLTSTRETCHY == static_cast<DWORD>(DDFXCAPS_BLTSTRETCHY));

    // DDSCAPS2_* & DDBLTFX_*
    EXPECT(bw::dx7::kDDSCAPS2_HARDWAREDEINTERLACE == static_cast<DWORD>(DDSCAPS2_HARDWAREDEINTERLACE));
    EXPECT(bw::dx7::kDDSCAPS2_HINTDYNAMIC == static_cast<DWORD>(DDSCAPS2_HINTDYNAMIC));
    EXPECT(bw::dx7::kDDSCAPS2_HINTSTATIC == static_cast<DWORD>(DDSCAPS2_HINTSTATIC));
    EXPECT(bw::dx7::kDDSCAPS2_TEXTUREMANAGE == static_cast<DWORD>(DDSCAPS2_TEXTUREMANAGE));
    EXPECT(bw::dx7::kDDSCAPS2_MIPMAPSUBLEVEL == static_cast<DWORD>(DDSCAPS2_MIPMAPSUBLEVEL));
    EXPECT(bw::dx7::kDDBLTFX_MIRRORLEFTRIGHT == static_cast<DWORD>(DDBLTFX_MIRRORLEFTRIGHT));
    EXPECT(bw::dx7::kDDBLTFX_MIRRORUPDOWN == static_cast<DWORD>(DDBLTFX_MIRRORUPDOWN));

    // DirectDraw HRESULTs (DDERR_*) (P0-03)
    EXPECT(bw::dx7::kDD_OK == static_cast<HRESULT>(DD_OK));
    EXPECT(bw::dx7::kDDERR_GENERIC == static_cast<HRESULT>(DDERR_GENERIC));
    EXPECT(bw::dx7::kDDERR_INVALIDPARAMS == static_cast<HRESULT>(DDERR_INVALIDPARAMS));
    EXPECT(bw::dx7::kDDERR_OUTOFMEMORY == static_cast<HRESULT>(DDERR_OUTOFMEMORY));
    EXPECT(bw::dx7::kDDERR_UNSUPPORTED == static_cast<HRESULT>(DDERR_UNSUPPORTED));
    EXPECT(bw::dx7::kDDERR_CANNOTATTACHSURFACE == static_cast<HRESULT>(DDERR_CANNOTATTACHSURFACE));
    EXPECT(bw::dx7::kDDERR_CANNOTDETACHSURFACE == static_cast<HRESULT>(DDERR_CANNOTDETACHSURFACE));
    EXPECT(bw::dx7::kDDERR_INVALIDCAPS == static_cast<HRESULT>(DDERR_INVALIDCAPS));
    EXPECT(bw::dx7::kDDERR_INVALIDCLIPLIST == static_cast<HRESULT>(DDERR_INVALIDCLIPLIST));
    EXPECT(bw::dx7::kDDERR_INVALIDMODE == static_cast<HRESULT>(DDERR_INVALIDMODE));
    EXPECT(bw::dx7::kDDERR_INVALIDOBJECT == static_cast<HRESULT>(DDERR_INVALIDOBJECT));
    EXPECT(bw::dx7::kDDERR_INVALIDPIXELFORMAT == static_cast<HRESULT>(DDERR_INVALIDPIXELFORMAT));
    EXPECT(bw::dx7::kDDERR_INVALIDRECT == static_cast<HRESULT>(DDERR_INVALIDRECT));
    EXPECT(bw::dx7::kDDERR_LOCKEDSURFACES == static_cast<HRESULT>(DDERR_LOCKEDSURFACES));
    EXPECT(bw::dx7::kDDERR_NOCOLORKEY == static_cast<HRESULT>(DDERR_NOCOLORKEY));
    EXPECT(bw::dx7::kDDERR_NOEXCLUSIVEMODE == static_cast<HRESULT>(DDERR_NOEXCLUSIVEMODE));
    EXPECT(bw::dx7::kDDERR_NOTFOUND == static_cast<HRESULT>(DDERR_NOTFOUND));
    EXPECT(bw::dx7::kDDERR_SURFACEALREADYATTACHED == static_cast<HRESULT>(DDERR_SURFACEALREADYATTACHED));
    EXPECT(bw::dx7::kDDERR_SURFACEBUSY == static_cast<HRESULT>(DDERR_SURFACEBUSY));
    EXPECT(bw::dx7::kDDERR_SURFACELOST == static_cast<HRESULT>(DDERR_SURFACELOST));
    EXPECT(bw::dx7::kDDERR_SURFACENOTATTACHED == static_cast<HRESULT>(DDERR_SURFACENOTATTACHED));
    EXPECT(bw::dx7::kDDERR_WASSTILLDRAWING == static_cast<HRESULT>(DDERR_WASSTILLDRAWING));
    EXPECT(bw::dx7::kDDERR_CLIPPERISUSINGHWND == static_cast<HRESULT>(DDERR_CLIPPERISUSINGHWND));
    EXPECT(bw::dx7::kDDERR_NOCLIPPERATTACHED == static_cast<HRESULT>(DDERR_NOCLIPPERATTACHED));
    EXPECT(bw::dx7::kDDERR_HWNDSUBCLASSED == static_cast<HRESULT>(DDERR_HWNDSUBCLASSED));
    EXPECT(bw::dx7::kDDERR_HWNDALREADYSET == static_cast<HRESULT>(DDERR_HWNDALREADYSET));
    EXPECT(bw::dx7::kDDERR_EXCLUSIVEMODEALREADYSET == static_cast<HRESULT>(DDERR_EXCLUSIVEMODEALREADYSET));
    EXPECT(bw::dx7::kDDERR_NOTFLIPPABLE == static_cast<HRESULT>(DDERR_NOTFLIPPABLE));
    EXPECT(bw::dx7::kDDERR_NOTLOCKED == static_cast<HRESULT>(DDERR_NOTLOCKED));
    EXPECT(bw::dx7::kDDERR_NODC == static_cast<HRESULT>(DDERR_NODC));
    EXPECT(bw::dx7::kDDERR_IMPLICITLYCREATED == static_cast<HRESULT>(DDERR_IMPLICITLYCREATED));
    EXPECT(bw::dx7::kDDERR_DCALREADYCREATED == static_cast<HRESULT>(DDERR_DCALREADYCREATED));
    EXPECT(bw::dx7::kDDERR_NOTPAGELOCKED == static_cast<HRESULT>(DDERR_NOTPAGELOCKED));
    EXPECT(bw::dx7::kDDERR_MOREDATA == static_cast<HRESULT>(DDERR_MOREDATA));

    // Direct3D 7 HRESULTs (D3DERR_*) (P0-03)
    EXPECT(bw::dx7::kD3D_OK == static_cast<HRESULT>(D3D_OK));
    EXPECT(bw::dx7::kD3DERR_BADMAJORVERSION == static_cast<HRESULT>(D3DERR_BADMAJORVERSION));
    EXPECT(bw::dx7::kD3DERR_BADMINORVERSION == static_cast<HRESULT>(D3DERR_BADMINORVERSION));
    EXPECT(bw::dx7::kD3DERR_INVALID_DEVICE == static_cast<HRESULT>(D3DERR_INVALID_DEVICE));
    EXPECT(bw::dx7::kD3DERR_INITFAILED == static_cast<HRESULT>(D3DERR_INITFAILED));
    EXPECT(bw::dx7::kD3DERR_INVALIDCURRENTVIEWPORT == static_cast<HRESULT>(D3DERR_INVALIDCURRENTVIEWPORT));
    EXPECT(bw::dx7::kD3DERR_INVALIDPRIMITIVETYPE == static_cast<HRESULT>(D3DERR_INVALIDPRIMITIVETYPE));
    EXPECT(bw::dx7::kD3DERR_INVALIDVERTEXTYPE == static_cast<HRESULT>(D3DERR_INVALIDVERTEXTYPE));
    EXPECT(bw::dx7::kD3DERR_ZBUFF_NEEDS_SYSTEMMEMORY == static_cast<HRESULT>(D3DERR_ZBUFF_NEEDS_SYSTEMMEMORY));
    EXPECT(bw::dx7::kD3DERR_ZBUFF_NEEDS_VIDEOMEMORY == static_cast<HRESULT>(D3DERR_ZBUFF_NEEDS_VIDEOMEMORY));
    EXPECT(bw::dx7::kD3DERR_INBEGIN == static_cast<HRESULT>(D3DERR_INBEGIN));
    EXPECT(bw::dx7::kD3DERR_NOTINBEGIN == static_cast<HRESULT>(D3DERR_NOTINBEGIN));
    EXPECT(bw::dx7::kD3DERR_VERTEXBUFFEROPTIMIZED == static_cast<HRESULT>(D3DERR_VERTEXBUFFEROPTIMIZED));
    EXPECT(bw::dx7::kD3DERR_VBUFCREATEFAILED == static_cast<HRESULT>(D3DERR_VBUF_CREATE_FAILED));
    EXPECT(bw::dx7::kD3DERR_VERTEXBUFFERLOCKED == static_cast<HRESULT>(D3DERR_VERTEXBUFFERLOCKED));
    EXPECT(bw::dx7::kD3DERR_VERTEXBUFFERUNLOCKFAILED == static_cast<HRESULT>(D3DERR_VERTEXBUFFERUNLOCKFAILED));
    EXPECT(bw::dx7::kD3DERR_UNSUPPORTEDCOLOROPERATION == static_cast<HRESULT>(D3DERR_UNSUPPORTEDCOLOROPERATION));
    EXPECT(bw::dx7::kD3DERR_UNSUPPORTEDCOLORARG == static_cast<HRESULT>(D3DERR_UNSUPPORTEDCOLORARG));
    EXPECT(bw::dx7::kD3DERR_UNSUPPORTEDALPHAOPERATION == static_cast<HRESULT>(D3DERR_UNSUPPORTEDALPHAOPERATION));
    EXPECT(bw::dx7::kD3DERR_UNSUPPORTEDALPHAARG == static_cast<HRESULT>(D3DERR_UNSUPPORTEDALPHAARG));
    EXPECT(bw::dx7::kD3DERR_TOOMANYOPERATIONS == static_cast<HRESULT>(D3DERR_TOOMANYOPERATIONS));
    EXPECT(bw::dx7::kD3DERR_CONFLICTINGTEXTUREFILTER == static_cast<HRESULT>(D3DERR_CONFLICTINGTEXTUREFILTER));
    EXPECT(bw::dx7::kD3DERR_INVALIDMATRIX == static_cast<HRESULT>(D3DERR_INVALIDMATRIX));
    EXPECT(bw::dx7::kD3DERR_INVALIDSTATEBLOCK == static_cast<HRESULT>(D3DERR_INVALIDSTATEBLOCK));
    EXPECT(bw::dx7::kD3DERR_INBEGINSTATEBLOCK == static_cast<HRESULT>(D3DERR_INBEGINSTATEBLOCK));
    EXPECT(bw::dx7::kD3DERR_NOTINBEGINSTATEBLOCK == static_cast<HRESULT>(D3DERR_NOTINBEGINSTATEBLOCK));

    // D3DDEVCAPS_* (P0-02 & P0-03)
    EXPECT(bw::dx7::kD3DDEVCAPS_FLOATTLVERTEX == static_cast<DWORD>(D3DDEVCAPS_FLOATTLVERTEX));
    EXPECT(bw::dx7::kD3DDEVCAPS_SORTINCREASINGZ == static_cast<DWORD>(D3DDEVCAPS_SORTINCREASINGZ));
    EXPECT(bw::dx7::kD3DDEVCAPS_SORTDECREASINGZ == static_cast<DWORD>(D3DDEVCAPS_SORTDECREASINGZ));
    EXPECT(bw::dx7::kD3DDEVCAPS_SORTEXACT == static_cast<DWORD>(D3DDEVCAPS_SORTEXACT));
    EXPECT(bw::dx7::kD3DDEVCAPS_EXECUTESYSTEMMEMORY == static_cast<DWORD>(D3DDEVCAPS_EXECUTESYSTEMMEMORY));
    EXPECT(bw::dx7::kD3DDEVCAPS_EXECUTEVIDEOMEMORY == static_cast<DWORD>(D3DDEVCAPS_EXECUTEVIDEOMEMORY));
    EXPECT(bw::dx7::kD3DDEVCAPS_TLVERTEXSYSTEMMEMORY == static_cast<DWORD>(D3DDEVCAPS_TLVERTEXSYSTEMMEMORY));
    EXPECT(bw::dx7::kD3DDEVCAPS_TLVERTEXVIDEOMEMORY == static_cast<DWORD>(D3DDEVCAPS_TLVERTEXVIDEOMEMORY));
    EXPECT(bw::dx7::kD3DDEVCAPS_TEXTURESYSTEMMEMORY == static_cast<DWORD>(D3DDEVCAPS_TEXTURESYSTEMMEMORY));
    EXPECT(bw::dx7::kD3DDEVCAPS_TEXTUREVIDEOMEMORY == static_cast<DWORD>(D3DDEVCAPS_TEXTUREVIDEOMEMORY));
    EXPECT(bw::dx7::kD3DDEVCAPS_DRAWPRIMTLVERTEX == static_cast<DWORD>(D3DDEVCAPS_DRAWPRIMTLVERTEX));
    EXPECT(bw::dx7::kD3DDEVCAPS_CANRENDERAFTERFLIP == static_cast<DWORD>(D3DDEVCAPS_CANRENDERAFTERFLIP));
    EXPECT(bw::dx7::kD3DDEVCAPS_TEXTURENONLOCALVIDMEM == static_cast<DWORD>(D3DDEVCAPS_TEXTURENONLOCALVIDMEM));
    EXPECT(bw::dx7::kD3DDEVCAPS_DRAWPRIMITIVES2 == static_cast<DWORD>(D3DDEVCAPS_DRAWPRIMITIVES2));
    EXPECT(bw::dx7::kD3DDEVCAPS_SEPARATETEXTUREMEMORIES == static_cast<DWORD>(D3DDEVCAPS_SEPARATETEXTUREMEMORIES));
    EXPECT(bw::dx7::kD3DDEVCAPS_DRAWPRIMITIVES2EX == static_cast<DWORD>(D3DDEVCAPS_DRAWPRIMITIVES2EX));
    EXPECT(bw::dx7::kD3DDEVCAPS_HWTRANSFORMANDLIGHT == static_cast<DWORD>(D3DDEVCAPS_HWTRANSFORMANDLIGHT));
    EXPECT(bw::dx7::kD3DDEVCAPS_CANBLTSYSTONONLOCAL == static_cast<DWORD>(D3DDEVCAPS_CANBLTSYSTONONLOCAL));
    EXPECT(bw::dx7::kD3DDEVCAPS_HWRASTERIZATION == static_cast<DWORD>(D3DDEVCAPS_HWRASTERIZATION));

    // D3DPSHADECAPS_* (P0-03)
    EXPECT(bw::dx7::kD3DPSHADECAPS_COLORFLATRGB == static_cast<DWORD>(D3DPSHADECAPS_COLORFLATRGB));
    EXPECT(bw::dx7::kD3DPSHADECAPS_COLORGOURAUDRGB == static_cast<DWORD>(D3DPSHADECAPS_COLORGOURAUDRGB));
    EXPECT(bw::dx7::kD3DPSHADECAPS_SPECULARFLATRGB == static_cast<DWORD>(D3DPSHADECAPS_SPECULARFLATRGB));
    EXPECT(bw::dx7::kD3DPSHADECAPS_SPECULARGOURAUDRGB == static_cast<DWORD>(D3DPSHADECAPS_SPECULARGOURAUDRGB));
    EXPECT(bw::dx7::kD3DPSHADECAPS_ALPHAFLATBLEND == static_cast<DWORD>(D3DPSHADECAPS_ALPHAFLATBLEND));
    EXPECT(bw::dx7::kD3DPSHADECAPS_ALPHAGOURAUDBLEND == static_cast<DWORD>(D3DPSHADECAPS_ALPHAGOURAUDBLEND));
    EXPECT(bw::dx7::kD3DPSHADECAPS_FOGFLAT == static_cast<DWORD>(D3DPSHADECAPS_FOGFLAT));
    EXPECT(bw::dx7::kD3DPSHADECAPS_FOGGOURAUD == static_cast<DWORD>(D3DPSHADECAPS_FOGGOURAUD));

    // Struct binary-layout parity with Windows SDK headers
    EXPECT(sizeof(bw::dx7::DDSURFACEDESC) == sizeof(::DDSURFACEDESC));
    EXPECT(sizeof(bw::dx7::DDSURFACEDESC2) == sizeof(::DDSURFACEDESC2));
    EXPECT(sizeof(bw::dx7::DDCAPS) == sizeof(::DDCAPS));
    EXPECT(sizeof(bw::dx7::DDPIXELFORMAT) == sizeof(::DDPIXELFORMAT));
    EXPECT(sizeof(bw::dx7::DDBLTFX) == sizeof(::DDBLTFX));
    EXPECT(sizeof(bw::dx7::D3DDEVICEDESC7) == sizeof(::D3DDEVICEDESC7));
    EXPECT(sizeof(bw::dx7::D3DPRIMCAPS) == sizeof(::D3DPRIMCAPS));
    EXPECT(sizeof(bw::dx7::D3DLIGHT7) == sizeof(::D3DLIGHT7));
    EXPECT(sizeof(bw::dx7::D3DMATERIAL7) == sizeof(::D3DMATERIAL7));
}

void TestPauseBannerAndTacticalOverlayWarp() {
    using namespace bw::dx7;

    // 1. Slow breathing pulse alpha curve (2.8s period, smooth [0.38..0.94]).
    const float a0 = ComputePauseBannerPulseAlpha(0.0);
    const float aQuarter = ComputePauseBannerPulseAlpha(0.7);
    const float aHalf = ComputePauseBannerPulseAlpha(1.4);
    const float aFull = ComputePauseBannerPulseAlpha(2.8);
    EXPECT(std::fabs(a0 - 0.94f) < 1e-4f);
    EXPECT(std::fabs(aQuarter - 0.66f) < 1e-3f);
    EXPECT(std::fabs(aHalf - 0.38f) < 1e-4f);
    EXPECT(std::fabs(aFull - 0.94f) < 1e-4f);

    // 2. Bridge state round-trip and BeginBridgeFrame clearing.
    ResetBridgeState();
    BwDx7PauseBannerState ban{1u, bw::dx7_bridge::kPauseBannerLangRu, 0u, 0u};
    SetBridgePauseBanner(&ban);
    const BwDx7PauseBannerState gotBan = GetBridgePauseBanner();
    EXPECT(gotBan.active == 1u && gotBan.language == bw::dx7_bridge::kPauseBannerLangRu);

    BwDx7PauseSegment segs[2]{};
    segs[0] = {{0.0f, 0.0f, 0.0f}, {10.0f, 0.0f, 0.0f}, bw::dx7_bridge::kPauseSegmentFlagSelected};
    segs[1] = {{5.0f, 5.0f, 0.0f}, {15.0f, 5.0f, 0.0f}, 0u};
    BwDx7PauseMarker mk[2]{};
    mk[0] = {{10.0f, 0.0f, 0.0f}, bw::dx7_bridge::kPauseMarkerKindSelectedDest, 1.0f};
    mk[1] = {{15.0f, 5.0f, 0.0f}, bw::dx7_bridge::kPauseMarkerKindFailed, 0.75f};
    SubmitBridgePauseOverlay(segs, 2u, mk, 2u);

    std::vector<BwDx7PauseSegment> outSegs;
    std::vector<BwDx7PauseMarker> outMarkers;
    CopyBridgeSubmittedPauseOverlay(outSegs, outMarkers);
    EXPECT(outSegs.size() == 2u && outMarkers.size() == 2u);

    BeginBridgeFrame();
    CopyBridgeSubmittedPauseOverlay(outSegs, outMarkers);
    EXPECT(outSegs.empty() && outMarkers.empty());
    EXPECT(GetBridgePauseBanner().active == 1u); // banner persists until explicitly cleared/Reset
    ResetBridgeState();
    EXPECT(GetBridgePauseBanner().active == 0u);

    // 3. WARP rendering test for ExecutePauseOverlayPass + RenderPauseBannerToTarget (EN & RU).
    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    D3D11Backend backend;
    EXPECT(backend.Initialize(opts));

    constexpr uint32_t kW = 640u;
    constexpr uint32_t kH = 480u;
    auto reg = std::make_shared<SurfaceRegistry>();
    bw::dx7::DDSURFACEDESC2 targetDesc{};
    targetDesc.dwSize = sizeof(targetDesc);
    targetDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT;
    targetDesc.dwWidth = kW;
    targetDesc.dwHeight = kH;
    targetDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE;
    Dx7Surface* target = nullptr;
    EXPECT(SUCCEEDED(Dx7Surface::Create(reg, targetDesc, kW, kH, 32u, &target)));
    EXPECT(target != nullptr);
    ID3D11RenderTargetView* rtv = target ? backend.EnsureSurfaceRtv(target) : nullptr;
    EXPECT(rtv != nullptr);

    if (rtv) {
        const float clearBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        backend.GetContext()->ClearRenderTargetView(rtv, clearBlack);

        bw::dx7::D3DVIEWPORT7 vp{0u, 0u, kW, kH, 0.0f, 1.0f};
        const ProjectedPauseSegment pSegs[2] = {
            {80.0f, 240.0f, 220.0f, 240.0f, bw::dx7_bridge::kPauseSegmentFlagSelected},
            {80.0f, 320.0f, 220.0f, 320.0f, 0u},
        };
        const ProjectedPauseMarker pMarkers[3] = {
            {220.0f, 240.0f, bw::dx7_bridge::kPauseMarkerKindSelectedDest, 1.0f},
            {220.0f, 320.0f, bw::dx7_bridge::kPauseMarkerKindAllyDest, 1.0f},
            {420.0f, 280.0f, bw::dx7_bridge::kPauseMarkerKindFailed, 1.0f},
        };
        EXPECT(backend.ExecutePauseOverlayPass(target, vp, pSegs, 2u, pMarkers, 3u));

        // Verify EN and RU TopCenter pause banners render crisply onto the target.
        BwDx7PauseBannerState enBan{1u, bw::dx7_bridge::kPauseBannerLangEn, 0u, 0u};
        EXPECT(backend.RenderPauseBannerToTarget(rtv, kW, kH, enBan, 0.90f));
        BwDx7PauseBannerState ruBan{1u, bw::dx7_bridge::kPauseBannerLangRu, 0u, 0u};
        EXPECT(backend.RenderPauseBannerToTarget(rtv, kW, kH, ruBan, 0.85f));

        const auto st = backend.GetStats();
        EXPECT(st.pauseOverlayPassesRendered == 1u);
        EXPECT(st.pauseSegmentsRendered == 2u);
        EXPECT(st.pauseMarkersRendered == 3u);
        EXPECT(st.pauseBannersRendered == 2u);

        // Read back target and verify non-black pixels at TopCenter banner, green selected line, and red X.
        std::vector<uint8_t> rb;
        uint32_t rw = 0u, rh = 0u;
        EXPECT(backend.ReadbackTexture2D(target->GpuCacheRef().texture, 0u, rb, rw, rh));
        EXPECT(rw == kW && rh == kH);

        uint32_t topBannerLit = 0u;
        for (uint32_t y = 8u; y < 70u; ++y) {
            for (uint32_t x = kW / 2u - 80u; x < kW / 2u + 80u; ++x) {
                const size_t idx = (static_cast<size_t>(y) * rw + x) * 4u;
                if (rb[idx + 0u] > 40u || rb[idx + 1u] > 40u || rb[idx + 2u] > 40u) {
                    ++topBannerLit;
                }
            }
        }
        EXPECT(topBannerLit > 100u);

        // Selected green line midpoint (150, 240) should have dominant green channel.
        const size_t selIdx = (240u * rw + 150u) * 4u;
        EXPECT(rb[selIdx + 1u] > 150u && rb[selIdx + 1u] > rb[selIdx + 0u]);

        // Failed red X center (420, 280) should have dominant red channel.
        const size_t failIdx = (280u * rw + 420u) * 4u;
        EXPECT(rb[failIdx + 0u] > 150u && rb[failIdx + 0u] > rb[failIdx + 1u]);
    }

    if (target) {
        target->GpuCacheRef().ReleaseAll();
        target->Release();
    }
    backend.Shutdown();
    EXPECT(backend.GetLastShutdownDeviceRefCount() == 0u);
}

// Minimal self-contained uncompressed-DEFLATE RGBA8 PNG encoder for unit tests (zero WIC dependency).
std::vector<uint8_t> EncodeTestRgbaPng(uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba) {
    auto appendU32Be = [](std::vector<uint8_t>& dst, uint32_t v) {
        dst.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
        dst.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
        dst.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
        dst.push_back(static_cast<uint8_t>(v & 0xFFu));
    };

    auto crc32 = [](const uint8_t* data, size_t len) -> uint32_t {
        uint32_t c = 0xFFFFFFFFu;
        for (size_t i = 0u; i < len; ++i) {
            c ^= data[i];
            for (int b = 0; b < 8; ++b) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
            }
        }
        return c ^ 0xFFFFFFFFu;
    };

    auto appendChunk = [&](std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& payload) {
        appendU32Be(out, static_cast<uint32_t>(payload.size()));
        const size_t typePos = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), payload.begin(), payload.end());
        const uint32_t crc = crc32(out.data() + typePos, 4u + payload.size());
        appendU32Be(out, crc);
    };

    // Build raw filtered scanlines (filter byte 0 per row).
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(height) * (1u + static_cast<size_t>(width) * 4u));
    for (uint32_t y = 0u; y < height; ++y) {
        raw.push_back(0u);
        const size_t rowOff = static_cast<size_t>(y) * width * 4u;
        raw.insert(raw.end(), rgba.begin() + rowOff, rgba.begin() + rowOff + static_cast<size_t>(width) * 4u);
    }

    // Wrap raw scanlines in valid zlib stored blocks (max 65535 bytes per block).
    std::vector<uint8_t> zlibData;
    zlibData.push_back(0x78u);
    zlibData.push_back(0x01u);
    size_t pos = 0u;
    while (pos < raw.size()) {
        const size_t chunk = std::min<size_t>(65535u, raw.size() - pos);
        const bool isFinal = (pos + chunk == raw.size());
        zlibData.push_back(isFinal ? 0x01u : 0x00u);
        const uint16_t len16 = static_cast<uint16_t>(chunk);
        const uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zlibData.push_back(static_cast<uint8_t>(len16 & 0xFFu));
        zlibData.push_back(static_cast<uint8_t>((len16 >> 8u) & 0xFFu));
        zlibData.push_back(static_cast<uint8_t>(nlen16 & 0xFFu));
        zlibData.push_back(static_cast<uint8_t>((nlen16 >> 8u) & 0xFFu));
        zlibData.insert(zlibData.end(), raw.begin() + pos, raw.begin() + pos + chunk);
        pos += chunk;
    }

    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    for (uint8_t b : raw) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    appendU32Be(zlibData, (s2 << 16u) | s1);

    std::vector<uint8_t> png = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    std::vector<uint8_t> ihdr;
    appendU32Be(ihdr, width);
    appendU32Be(ihdr, height);
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(6u); // RGBA
    ihdr.push_back(0u); // compression
    ihdr.push_back(0u); // filter
    ihdr.push_back(0u); // interlace
    appendChunk(png, "IHDR", ihdr);
    appendChunk(png, "IDAT", zlibData);
    appendChunk(png, "IEND", {});
    return png;
}

std::vector<uint8_t> BuildSyntheticDds(
    uint32_t width,
    uint32_t height,
    uint32_t mipCount,
    bool useDx10,
    uint32_t legacyFourCc,
    bool legacyRgba32,
    bool legacyBgra32,
    DXGI_FORMAT dx10Format,
    const std::vector<uint8_t>& pixelPayload
) {
    struct LocalDdsPf {
        uint32_t dwSize = 32u;
        uint32_t dwFlags = 0u;
        uint32_t dwFourCC = 0u;
        uint32_t dwRGBBitCount = 0u;
        uint32_t dwRBitMask = 0u;
        uint32_t dwGBitMask = 0u;
        uint32_t dwBBitMask = 0u;
        uint32_t dwABitMask = 0u;
    };
    struct LocalDdsHeader {
        uint32_t dwSize = 124u;
        uint32_t dwFlags = 0x1u | 0x2u | 0x4u | 0x1000u;
        uint32_t dwHeight = 0u;
        uint32_t dwWidth = 0u;
        uint32_t dwPitchOrLinearSize = 0u;
        uint32_t dwDepth = 0u;
        uint32_t dwMipMapCount = 1u;
        uint32_t dwReserved1[11]{};
        LocalDdsPf ddspf{};
        uint32_t dwCaps = 0x1000u;
        uint32_t dwCaps2 = 0u;
        uint32_t dwCaps3 = 0u;
        uint32_t dwCaps4 = 0u;
        uint32_t dwReserved2 = 0u;
    };
    struct LocalDx10Header {
        uint32_t dxgiFormat = 0u;
        uint32_t resourceDimension = 3u;
        uint32_t miscFlag = 0u;
        uint32_t arraySize = 1u;
        uint32_t miscFlags2 = 0u;
    };

    LocalDdsHeader hdr{};
    hdr.dwWidth = width;
    hdr.dwHeight = height;
    hdr.dwMipMapCount = mipCount;
    if (mipCount > 1u) {
        hdr.dwFlags |= 0x20000u;
        hdr.dwCaps |= 0x400008u;
    }

    if (useDx10) {
        hdr.ddspf.dwFlags = 0x4u;
        hdr.ddspf.dwFourCC = static_cast<uint32_t>('D') | (static_cast<uint32_t>('X') << 8u) |
                             (static_cast<uint32_t>('1') << 16u) | (static_cast<uint32_t>('0') << 24u);
    } else if (legacyFourCc != 0u) {
        hdr.ddspf.dwFlags = 0x4u;
        hdr.ddspf.dwFourCC = legacyFourCc;
    } else if (legacyRgba32 || legacyBgra32) {
        hdr.ddspf.dwFlags = 0x41u;
        hdr.ddspf.dwRGBBitCount = 32u;
        hdr.ddspf.dwRBitMask = legacyRgba32 ? 0x000000FFu : 0x00FF0000u;
        hdr.ddspf.dwGBitMask = 0x0000FF00u;
        hdr.ddspf.dwBBitMask = legacyRgba32 ? 0x00FF0000u : 0x000000FFu;
        hdr.ddspf.dwABitMask = 0xFF000000u;
    }

    std::vector<uint8_t> out;
    out.reserve(4u + sizeof(hdr) + (useDx10 ? sizeof(LocalDx10Header) : 0u) + pixelPayload.size());
    const uint8_t magic[4] = {'D', 'D', 'S', ' '};
    out.insert(out.end(), magic, magic + 4);
    const auto* hdrBytes = reinterpret_cast<const uint8_t*>(&hdr);
    out.insert(out.end(), hdrBytes, hdrBytes + sizeof(hdr));
    if (useDx10) {
        LocalDx10Header dx10{};
        dx10.dxgiFormat = static_cast<uint32_t>(dx10Format);
        const auto* dx10Bytes = reinterpret_cast<const uint8_t*>(&dx10);
        out.insert(out.end(), dx10Bytes, dx10Bytes + sizeof(dx10));
    }
    out.insert(out.end(), pixelPayload.begin(), pixelPayload.end());
    return out;
}

bool WriteBinaryFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return ofs.good();
}

bool BumpFileLastWriteTimeSeconds(const std::filesystem::path& path, int64_t deltaSeconds) {
    HANDLE hFile = CreateFileW(
        path.c_str(),
        FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }
    FILETIME ftCreate{};
    FILETIME ftAccess{};
    FILETIME ftWrite{};
    if (!GetFileTime(hFile, &ftCreate, &ftAccess, &ftWrite)) {
        CloseHandle(hFile);
        return false;
    }
    ULARGE_INTEGER uli{};
    uli.LowPart = ftWrite.dwLowDateTime;
    uli.HighPart = ftWrite.dwHighDateTime;
    uli.QuadPart += static_cast<uint64_t>(deltaSeconds * 10000000LL);
    ftWrite.dwLowDateTime = uli.LowPart;
    ftWrite.dwHighDateTime = uli.HighPart;
    const BOOL ok = SetFileTime(hFile, nullptr, nullptr, &ftWrite);
    CloseHandle(hFile);
    return ok != FALSE;
}

void TestStage55AssetLoaderAndWarp() {
    using namespace bw::dx7;

    const auto tempDir = MakeUniqueTempDir(L"s55_assets");
    const std::wstring baseDir = tempDir.wstring();
    const auto assetsTerrainDir = tempDir / L"bw_assets" / L"terrain";
    std::error_code ec;
    std::filesystem::create_directories(assetsTerrainDir, ec);

    // 1. ResolveAssetPath: path traversal rejection & extension priority (.dds -> .png -> .tga -> .jpg -> .bmp).
    EXPECT(ResolveAssetPath(L"", "terrain/grass").empty());
    EXPECT(ResolveAssetPath(baseDir, "").empty());
    EXPECT(ResolveAssetPath(baseDir, "/terrain/grass").empty());
    EXPECT(ResolveAssetPath(baseDir, "\\terrain\\grass").empty());
    EXPECT(ResolveAssetPath(baseDir, "../secret.png").empty());
    EXPECT(ResolveAssetPath(baseDir, "terrain/../secret.png").empty());
    EXPECT(ResolveAssetPath(baseDir, "terrain\\..\\secret.png").empty());
    EXPECT(ResolveAssetPath(baseDir, "C:/Windows/win.ini").empty());
    EXPECT(ResolveAssetPath(baseDir, "C:terrain/grass.png").empty());
    EXPECT(ResolveAssetPath(baseDir, "terrain/grass:ads").empty());
    EXPECT(ResolveAssetPath(baseDir, "terrain//grass").empty());
    EXPECT(ResolveAssetPath(baseDir, "terrain/.").empty());
    EXPECT(ResolveAssetPath(baseDir, "terrain/..").empty());
    EXPECT(ResolveAssetPath(baseDir, "terrain/grass/").empty());
    EXPECT(ResolveAssetPath(baseDir, "terrain/grass.").empty());

    const std::vector<uint8_t> dummy = {'O', 'K'};
    EXPECT(WriteBinaryFile(assetsTerrainDir / L"prio.bmp", dummy));
    EXPECT(WriteBinaryFile(assetsTerrainDir / L"prio.jpg", dummy));
    EXPECT(WriteBinaryFile(assetsTerrainDir / L"prio.tga", dummy));
    EXPECT(WriteBinaryFile(assetsTerrainDir / L"prio.png", dummy));
    EXPECT(WriteBinaryFile(assetsTerrainDir / L"prio.dds", dummy));

    EXPECT(ResolveAssetPath(baseDir, "terrain/prio") == (assetsTerrainDir / L"prio.dds").wstring());
    std::filesystem::remove(assetsTerrainDir / L"prio.dds", ec);
    EXPECT(ResolveAssetPath(baseDir, "terrain/prio") == (assetsTerrainDir / L"prio.png").wstring());
    std::filesystem::remove(assetsTerrainDir / L"prio.png", ec);
    EXPECT(ResolveAssetPath(baseDir, "terrain/prio") == (assetsTerrainDir / L"prio.tga").wstring());
    std::filesystem::remove(assetsTerrainDir / L"prio.tga", ec);
    EXPECT(ResolveAssetPath(baseDir, "terrain/prio") == (assetsTerrainDir / L"prio.jpg").wstring());
    std::filesystem::remove(assetsTerrainDir / L"prio.jpg", ec);
    EXPECT(ResolveAssetPath(baseDir, "terrain/prio") == (assetsTerrainDir / L"prio.bmp").wstring());
    std::filesystem::remove(assetsTerrainDir / L"prio.bmp", ec);
    EXPECT(ResolveAssetPath(baseDir, "terrain/prio").empty());

    // Explicit extension and dotted parent folder.
    EXPECT(WriteBinaryFile(assetsTerrainDir / L"explicit.dds", dummy));
    EXPECT(ResolveAssetPath(baseDir, "terrain/explicit.png").empty());
    EXPECT(ResolveAssetPath(baseDir, "terrain/explicit.dds") == (assetsTerrainDir / L"explicit.dds").wstring());
    EXPECT(WriteBinaryFile(tempDir / L"bw_assets" / L"v1.2" / L"leaf.png", dummy));
    EXPECT(ResolveAssetPath(baseDir, "v1.2/leaf") == (tempDir / L"bw_assets" / L"v1.2" / L"leaf.png").wstring());

    // 2. PNG decoding, premultiplied-safe RGB mip filtering, and foliage alpha-coverage preservation.
    {
        // Build a 64x64 non-uniform multi-blade foliage tuft with tapering blade tips and
        // anti-aliased edges on transparent black so mip 2 (16x16) has a realistic alpha distribution.
        constexpr uint32_t kW = 64u;
        constexpr uint32_t kH = 64u;
        std::vector<uint8_t> foliageRgba(kW * kH * 4u, 0u);
        for (uint32_t y = 0u; y < kH; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kH); // 0=top, 1=root
            for (uint32_t x = 0u; x < kW; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kW);
                float maxAlpha = 0.0f;
                // 7 tapered grass blades across the tuft width.
                static constexpr float kBladeCenters[7] = {0.14f, 0.26f, 0.38f, 0.50f, 0.62f, 0.74f, 0.86f};
                static constexpr float kBladeTops[7] = {0.32f, 0.16f, 0.08f, 0.05f, 0.12f, 0.22f, 0.36f};
                for (int b = 0; b < 7; ++b) {
                    if (v < kBladeTops[b]) continue;
                    const float t = (v - kBladeTops[b]) / (1.0f - kBladeTops[b]); // 0=tip, 1=root
                    const float halfWidth = 0.008f + 0.030f * t;
                    const float bend = (static_cast<float>(b - 3) * 0.015f) * (1.0f - t) * (1.0f - t);
                    const float dist = std::fabs(u - (kBladeCenters[b] + bend));
                    if (dist <= halfWidth) {
                        maxAlpha = 1.0f;
                    } else if (dist <= halfWidth + 0.012f) {
                        const float edge = 1.0f - (dist - halfWidth) / 0.012f;
                        maxAlpha = std::max(maxAlpha, edge);
                    }
                }
                const uint8_t a = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(maxAlpha * 255.0f)), 0, 255));
                const size_t idx = (static_cast<size_t>(y) * kW + x) * 4u;
                if (a > 0u) {
                    foliageRgba[idx + 0u] = 40u;
                    foliageRgba[idx + 1u] = 210u;
                    foliageRgba[idx + 2u] = 60u;
                    foliageRgba[idx + 3u] = a;
                } else {
                    // Transparent black background to verify alpha-weighted filtering avoids dark fringes.
                    foliageRgba[idx + 0u] = 0u;
                    foliageRgba[idx + 1u] = 0u;
                    foliageRgba[idx + 2u] = 0u;
                    foliageRgba[idx + 3u] = 0u;
                }
            }
        }

        const std::vector<uint8_t> pngBytes = EncodeTestRgbaPng(kW, kH, foliageRgba);

        TextureLoadOptions optsNoCov{};
        optsNoCov.srgb = false;
        optsNoCov.generateMips = true;
        optsNoCov.preserveAlphaCoverage = false;
        DecodedTexture2D decNoCov{};
        EXPECT(DecodeImageFromMemory(pngBytes.data(), pngBytes.size(), optsNoCov, decNoCov));
        EXPECT(decNoCov.width == kW && decNoCov.height == kH);
        EXPECT(decNoCov.mipCount == 7u && decNoCov.mips.size() == 7u);
        EXPECT(decNoCov.format == DXGI_FORMAT_R8G8B8A8_UNORM);

        // Verify premultiplied-safe RGB preservation on mip 1 edge pixels (no dark halo bleed).
        const auto& mip1 = decNoCov.mips[1];
        uint32_t checkedEdgePixels = 0u;
        for (size_t i = 0u; i < static_cast<size_t>(mip1.width) * mip1.height; ++i) {
            const uint8_t a = mip1.data[i * 4u + 3u];
            if (a > 0u && a < 200u) {
                EXPECT(mip1.data[i * 4u + 0u] >= 38u && mip1.data[i * 4u + 0u] <= 42u);
                EXPECT(mip1.data[i * 4u + 1u] >= 208u && mip1.data[i * 4u + 1u] <= 212u);
                EXPECT(mip1.data[i * 4u + 2u] >= 58u && mip1.data[i * 4u + 2u] <= 62u);
                ++checkedEdgePixels;
            }
        }
        EXPECT(checkedEdgePixels > 0u);

        TextureLoadOptions optsCov{};
        optsCov.srgb = false;
        optsCov.generateMips = true;
        optsCov.preserveAlphaCoverage = true;
        optsCov.alphaCoverageRef = 0.38f;
        DecodedTexture2D decCov{};
        EXPECT(DecodeImageFromMemory(pngBytes.data(), pngBytes.size(), optsCov, decCov));
        EXPECT(decCov.mipCount == 7u);

        auto measureCoverage = [](const DecodedTexture2D::MipSlice& m, float ref) -> float {
            const size_t n = static_cast<size_t>(m.width) * m.height;
            size_t hit = 0u;
            for (size_t i = 0u; i < n; ++i) {
                if (static_cast<float>(m.data[i * 4u + 3u]) / 255.0f >= ref) {
                    ++hit;
                }
            }
            return static_cast<float>(hit) / static_cast<float>(n);
        };

        const float covMip0 = measureCoverage(decCov.mips[0], optsCov.alphaCoverageRef);
        const float covMip2Unpreserved = measureCoverage(decNoCov.mips[2], optsCov.alphaCoverageRef);
        const float covMip2Preserved = measureCoverage(decCov.mips[2], optsCov.alphaCoverageRef);
        EXPECT(covMip0 > 0.20f && covMip0 < 0.70f);
        EXPECT(std::fabs(covMip2Preserved - covMip0) <= 0.06f);
        EXPECT(std::fabs(covMip2Preserved - covMip0) <= std::fabs(covMip2Unpreserved - covMip0) + 0.02f);

        // sRGB & no-mip options + invalid PNG rejection.
        TextureLoadOptions optsSrgbNoMip{};
        optsSrgbNoMip.srgb = true;
        optsSrgbNoMip.generateMips = false;
        DecodedTexture2D decSrgb{};
        EXPECT(DecodeImageFromMemory(pngBytes.data(), pngBytes.size(), optsSrgbNoMip, decSrgb));
        EXPECT(decSrgb.format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB && decSrgb.mipCount == 1u);

        DecodedTexture2D badPng{};
        EXPECT(!DecodeImageFromMemory(pngBytes.data(), 16u, optsNoCov, badPng));
    }

    // 3. DDS native decoder (DX10 BC7/BC5, legacy DXT1/DXT3/DXT5/ATI2/RGBA8/BGRA8) & corrupt rejection.
    {
        auto fourCc = [](char a, char b, char c, char d) -> uint32_t {
            return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
                   (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8u) |
                   (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16u) |
                   (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24u);
        };

        // DX10 BC7_UNORM (8x8, 2 mips => 64 + 16 = 80 bytes).
        std::vector<uint8_t> bc7Payload(80u, 0x5Au);
        const auto ddsBc7 = BuildSyntheticDds(8u, 8u, 2u, true, 0u, false, false, DXGI_FORMAT_BC7_UNORM, bc7Payload);
        DecodedTexture2D dec{};
        TextureLoadOptions linearOpts{};
        linearOpts.srgb = false;
        EXPECT(DecodeImageFromMemory(ddsBc7.data(), ddsBc7.size(), linearOpts, dec));
        EXPECT(dec.width == 8u && dec.height == 8u && dec.mipCount == 2u && dec.format == DXGI_FORMAT_BC7_UNORM);
        EXPECT(dec.mips[0].slicePitch == 64u && dec.mips[1].slicePitch == 16u);

        TextureLoadOptions srgbOpts{};
        srgbOpts.srgb = true;
        EXPECT(DecodeDdsFromMemory(ddsBc7.data(), ddsBc7.size(), srgbOpts, dec));
        EXPECT(dec.format == DXGI_FORMAT_BC7_UNORM_SRGB);

        // DX10 BC5_UNORM (must stay strictly linear even when opts.srgb == true).
        const auto ddsBc5 = BuildSyntheticDds(8u, 8u, 2u, true, 0u, false, false, DXGI_FORMAT_BC5_UNORM, bc7Payload);
        EXPECT(DecodeDdsFromMemory(ddsBc5.data(), ddsBc5.size(), srgbOpts, dec));
        EXPECT(dec.format == DXGI_FORMAT_BC5_UNORM && dec.mipCount == 2u);

        // Legacy ATI2 (BC5 linear).
        std::vector<uint8_t> bc5SingleMip(64u, 0x80u);
        const auto ddsAti2 = BuildSyntheticDds(8u, 8u, 1u, false, fourCc('A', 'T', 'I', '2'), false, false, DXGI_FORMAT_UNKNOWN, bc5SingleMip);
        EXPECT(DecodeDdsFromMemory(ddsAti2.data(), ddsAti2.size(), srgbOpts, dec));
        EXPECT(dec.format == DXGI_FORMAT_BC5_UNORM && dec.mipCount == 1u);

        // Legacy DXT1 / BC1 (8x8, 2 mips => 32 + 8 = 40 bytes).
        std::vector<uint8_t> bc1Payload(40u, 0x33u);
        const auto ddsDxt1 = BuildSyntheticDds(8u, 8u, 2u, false, fourCc('D', 'X', 'T', '1'), false, false, DXGI_FORMAT_UNKNOWN, bc1Payload);
        EXPECT(DecodeDdsFromMemory(ddsDxt1.data(), ddsDxt1.size(), linearOpts, dec));
        EXPECT(dec.format == DXGI_FORMAT_BC1_UNORM && dec.mips[0].slicePitch == 32u && dec.mips[1].slicePitch == 8u);
        EXPECT(DecodeDdsFromMemory(ddsDxt1.data(), ddsDxt1.size(), srgbOpts, dec));
        EXPECT(dec.format == DXGI_FORMAT_BC1_UNORM_SRGB);

        // Legacy DXT3 / BC2 and DXT5 / BC3 (8x8, 2 mips => 64 + 16 = 80 bytes).
        const auto ddsDxt3 = BuildSyntheticDds(8u, 8u, 2u, false, fourCc('D', 'X', 'T', '3'), false, false, DXGI_FORMAT_UNKNOWN, bc7Payload);
        EXPECT(DecodeDdsFromMemory(ddsDxt3.data(), ddsDxt3.size(), linearOpts, dec));
        EXPECT(dec.format == DXGI_FORMAT_BC2_UNORM);
        const auto ddsDxt5 = BuildSyntheticDds(8u, 8u, 2u, false, fourCc('D', 'X', 'T', '5'), false, false, DXGI_FORMAT_UNKNOWN, bc7Payload);
        EXPECT(DecodeDdsFromMemory(ddsDxt5.data(), ddsDxt5.size(), linearOpts, dec));
        EXPECT(dec.format == DXGI_FORMAT_BC3_UNORM);

        // Legacy 1-mip RGBA8 (16x16) auto-builds full 5-mip chain when generateMips == true.
        std::vector<uint8_t> rgba16(16u * 16u * 4u, 200u);
        const auto ddsRgba = BuildSyntheticDds(16u, 16u, 1u, false, 0u, true, false, DXGI_FORMAT_UNKNOWN, rgba16);
        EXPECT(DecodeDdsFromMemory(ddsRgba.data(), ddsRgba.size(), linearOpts, dec));
        EXPECT(dec.format == DXGI_FORMAT_R8G8B8A8_UNORM && dec.mipCount == 5u && dec.mips.size() == 5u);

        // Legacy BGRA8 (8x8, 1 mip, generateMips == false).
        std::vector<uint8_t> bgra8(8u * 8u * 4u, 150u);
        const auto ddsBgra = BuildSyntheticDds(8u, 8u, 1u, false, 0u, false, true, DXGI_FORMAT_UNKNOWN, bgra8);
        TextureLoadOptions noMipOpts{};
        noMipOpts.generateMips = false;
        EXPECT(DecodeDdsFromMemory(ddsBgra.data(), ddsBgra.size(), noMipOpts, dec));
        EXPECT(dec.format == DXGI_FORMAT_B8G8R8A8_UNORM && dec.mipCount == 1u);

        // Corrupt / malformed DDS rejection checks.
        // 1) Truncated payload (1 byte short).
        EXPECT(!DecodeDdsFromMemory(ddsBc7.data(), ddsBc7.size() - 1u, linearOpts, dec));
        EXPECT(!DecodeDdsFromMemory(ddsDxt1.data(), ddsDxt1.size() - 1u, linearOpts, dec));
        // 2) Truncated header & truncated DX10 header.
        EXPECT(!DecodeDdsFromMemory(ddsDxt1.data(), 100u, linearOpts, dec));
        EXPECT(!DecodeDdsFromMemory(ddsBc7.data(), 140u, linearOpts, dec));
        // 3) Bad magic.
        auto badMagic = ddsDxt1;
        badMagic[2] = 'X';
        EXPECT(!DecodeDdsFromMemory(badMagic.data(), badMagic.size(), linearOpts, dec));
        // 4) Bad dwSize.
        auto badHdrSize = ddsDxt1;
        badHdrSize[4] = 100u;
        EXPECT(!DecodeDdsFromMemory(badHdrSize.data(), badHdrSize.size(), linearOpts, dec));
        // 5) Oversized dimensions (> 8192) & zero dimensions.
        const auto ddsOversized = BuildSyntheticDds(8193u, 8u, 1u, false, fourCc('D', 'X', 'T', '1'), false, false, DXGI_FORMAT_UNKNOWN, bc1Payload);
        EXPECT(!DecodeDdsFromMemory(ddsOversized.data(), ddsOversized.size(), linearOpts, dec));
        const auto ddsZero = BuildSyntheticDds(0u, 8u, 1u, false, fourCc('D', 'X', 'T', '1'), false, false, DXGI_FORMAT_UNKNOWN, bc1Payload);
        EXPECT(!DecodeDdsFromMemory(ddsZero.data(), ddsZero.size(), linearOpts, dec));
        // 6) Excessive mip count (10 mips for 8x8).
        const auto ddsBadMips = BuildSyntheticDds(8u, 8u, 10u, false, fourCc('D', 'X', 'T', '1'), false, false, DXGI_FORMAT_UNKNOWN, bc1Payload);
        EXPECT(!DecodeDdsFromMemory(ddsBadMips.data(), ddsBadMips.size(), linearOpts, dec));
        // 7) DDSD_MIPMAPCOUNT flag set with dwMipMapCount == 0.
        auto ddsZeroMipFlag = ddsDxt1;
        uint32_t zeroU32 = 0u;
        std::memcpy(ddsZeroMipFlag.data() + 4u + 24u, &zeroU32, sizeof(zeroU32));
        EXPECT(!DecodeDdsFromMemory(ddsZeroMipFlag.data(), ddsZeroMipFlag.size(), linearOpts, dec));
        // 8) Unsupported DX10 format (R32G32B32A32_FLOAT).
        const auto ddsBadDx10Fmt = BuildSyntheticDds(8u, 8u, 1u, true, 0u, false, false, DXGI_FORMAT_R32G32B32A32_FLOAT, std::vector<uint8_t>(1024u, 0u));
        EXPECT(!DecodeDdsFromMemory(ddsBadDx10Fmt.data(), ddsBadDx10Fmt.size(), linearOpts, dec));
    }

    // 4. WARP GPU SRV upload, throttled live hot-reload, BC5/BC7 upload, and ReleaseAll lifecycle.
    {
        D3D11BackendOptions warpOpts{};
        warpOpts.forceWarp = true;
        D3D11Backend backend;
        EXPECT(backend.Initialize(warpOpts));

        auto makeSolidPng = [](uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
            std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
            for (size_t i = 0u; i < static_cast<size_t>(w) * h; ++i) {
                rgba[i * 4u + 0u] = r;
                rgba[i * 4u + 1u] = g;
                rgba[i * 4u + 2u] = b;
                rgba[i * 4u + 3u] = a;
            }
            return EncodeTestRgbaPng(w, h, rgba);
        };

        auto readSrvMip0Pixel = [&](ID3D11ShaderResourceView* srv, uint8_t outRgba[4]) -> bool {
            if (!srv) return false;
            ID3D11Resource* res = nullptr;
            srv->GetResource(&res);
            if (!res) return false;
            ID3D11Texture2D* tex = nullptr;
            const HRESULT hr = res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex));
            res->Release();
            if (FAILED(hr) || !tex) return false;
            std::vector<uint8_t> pixels;
            uint32_t rw = 0u;
            uint32_t rh = 0u;
            const bool ok = backend.ReadbackTexture2D(tex, 0u, pixels, rw, rh);
            tex->Release();
            if (!ok || pixels.size() < 4u) return false;
            std::memcpy(outRgba, pixels.data(), 4u);
            return true;
        };

        Dx7AssetManager& mgr = backend.GetAssetManager();
        TextureLoadOptions loadOpts{};
        loadOpts.srgb = false;
        loadOpts.generateMips = true;
        loadOpts.preserveAlphaCoverage = false;

        // Missing file is negative-cached and throttled for 500ms.
        EXPECT(mgr.GetOrLoadTextureAt(backend.GetDevice(), baseDir, "test_tex", loadOpts, 1000u) == nullptr);

        const auto testPngPath = tempDir / L"bw_assets" / L"test_tex.png";
        EXPECT(WriteBinaryFile(testPngPath, makeSolidPng(16u, 16u, 220u, 30u, 20u, 255u)));

        // Within 500ms window -> still throttled (negative cache).
        EXPECT(mgr.GetOrLoadTextureAt(backend.GetDevice(), baseDir, "test_tex", loadOpts, 1250u) == nullptr);

        // Past 500ms window -> appears and uploads to WARP GPU!
        ID3D11ShaderResourceView* srv1 = mgr.GetOrLoadTextureAt(backend.GetDevice(), baseDir, "test_tex", loadOpts, 1600u);
        EXPECT(srv1 != nullptr);
        uint8_t px[4]{};
        EXPECT(readSrvMip0Pixel(srv1, px));
        EXPECT(px[0] == 220u && px[1] == 30u && px[2] == 20u && px[3] == 255u);

        // Modify file on disk (green) + advance LastWriteTime by +3s.
        EXPECT(WriteBinaryFile(testPngPath, makeSolidPng(16u, 16u, 25u, 210u, 45u, 255u)));
        EXPECT(BumpFileLastWriteTimeSeconds(testPngPath, 3));

        // Within 500ms window -> stays on cached srv1.
        EXPECT(mgr.GetOrLoadTextureAt(backend.GetDevice(), baseDir, "test_tex", loadOpts, 1900u) == srv1);

        // Past 500ms window -> hot-reloads green texture!
        ID3D11ShaderResourceView* srv2 = mgr.GetOrLoadTextureAt(backend.GetDevice(), baseDir, "test_tex", loadOpts, 2200u);
        EXPECT(srv2 != nullptr);
        EXPECT(readSrvMip0Pixel(srv2, px));
        EXPECT(px[0] == 25u && px[1] == 210u && px[2] == 45u && px[3] == 255u);

        // Verify MaybeHotReloadTextureAt (blue) + bump LastWriteTime by +6s.
        EXPECT(WriteBinaryFile(testPngPath, makeSolidPng(16u, 16u, 20u, 60u, 230u, 255u)));
        EXPECT(BumpFileLastWriteTimeSeconds(testPngPath, 6));
        EXPECT(!mgr.MaybeHotReloadTextureAt(backend.GetDevice(), "test_tex", 2400u));
        EXPECT(mgr.MaybeHotReloadTextureAt(backend.GetDevice(), "test_tex", 2800u));
        ID3D11ShaderResourceView* srv3 = mgr.GetOrLoadTextureAt(backend.GetDevice(), baseDir, "test_tex", loadOpts, 2850u);
        EXPECT(srv3 != nullptr);
        EXPECT(readSrvMip0Pixel(srv3, px));
        EXPECT(px[0] == 20u && px[1] == 60u && px[2] == 230u && px[3] == 255u);

        // Upload native BC7_UNORM and BC5_UNORM DDS files onto WARP GPU.
        const std::vector<uint8_t> bcPayload(80u, 0x42u);
        EXPECT(WriteBinaryFile(
            tempDir / L"bw_assets" / L"pbr" / L"albedo_bc7.dds",
            BuildSyntheticDds(8u, 8u, 2u, true, 0u, false, false, DXGI_FORMAT_BC7_UNORM, bcPayload)
        ));
        EXPECT(WriteBinaryFile(
            tempDir / L"bw_assets" / L"pbr" / L"normal_bc5.dds",
            BuildSyntheticDds(8u, 8u, 2u, true, 0u, false, false, DXGI_FORMAT_BC5_UNORM, bcPayload)
        ));

        ID3D11ShaderResourceView* srvBc7 = mgr.GetOrLoadTextureAt(backend.GetDevice(), baseDir, "pbr/albedo_bc7", loadOpts, 3000u);
        EXPECT(srvBc7 != nullptr);
        if (srvBc7) {
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};
            srvBc7->GetDesc(&d);
            EXPECT(d.Format == DXGI_FORMAT_BC7_UNORM && d.Texture2D.MipLevels == 2u);
        }

        TextureLoadOptions srgbRequested{};
        srgbRequested.srgb = true;
        ID3D11ShaderResourceView* srvBc5 = mgr.GetOrLoadTextureAt(backend.GetDevice(), baseDir, "pbr/normal_bc5", srgbRequested, 3000u);
        EXPECT(srvBc5 != nullptr);
        if (srvBc5) {
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};
            srvBc5->GetDesc(&d);
            EXPECT(d.Format == DXGI_FORMAT_BC5_UNORM && d.Texture2D.MipLevels == 2u);
        }

        EXPECT(mgr.GetCachedEntryCount() == 3u);

        // Shutdown must release all cached asset textures/SRVs deterministically with zero leaks.
        backend.Shutdown();
        EXPECT(backend.GetAssetManager().GetCachedEntryCount() == 0u);
        EXPECT(backend.GetLastShutdownDeviceRefCount() == 0u);
    }

    std::filesystem::remove_all(tempDir, ec);
}

void TestStage6PbrMaterialsAndWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    // 1. DX7 config [Graphics] HdContent parsing.
    {
        const Dx7Config defCfg = ParseDx7ConfigText("");
        EXPECT(defCfg.graphics.hdContent);
        const Dx7Config offCfg = ParseDx7ConfigText("[Graphics]\nHdContent=0\n");
        EXPECT(!offCfg.graphics.hdContent);
        const std::string summary = FormatDx7ConfigSummary(offCfg);
        EXPECT(summary.find("HdContent=0") != std::string::npos);
    }

    // 2. PBR manifest parsing and specificity priority (shared units_*.tga model scoping + wolf alphaTest + biome fallback).
    {
        const std::string manifest =
            "[material.hummer_body]\n"
            "Texture=hummer.png\n"
            "Albedo=pbr/vehicles/hummer/albedo\n"
            "Normal=pbr/vehicles/hummer/normal\n"
            "Orm=pbr/vehicles/hummer/orm\n"
            "NormalStrength=0.85\n"
            "FlipNormalY=1\n"
            "AoStrength=0.60\n"
            "\n"
            "[material.hummer_winter]\n"
            "Texture=hummer.png\n"
            "Biome=winter\n"
            "Albedo=pbr/vehicles/hummer_winter/albedo\n"
            "\n"
            "[material.ural_details]\n"
            "Texture=units_1.tga\n"
            "Model=ural\n"
            "Albedo=pbr/vehicles/ural_details/albedo\n"
            "\n"
            "[material.wolf_opaque]\n"
            "Texture=wolf.png\n"
            "AlphaTest=0\n"
            "Albedo=pbr/vehicles/wolf_body/albedo\n"
            "\n"
            "[material.wolf_cutout]\n"
            "Texture=wolf.png\n"
            "AlphaTest=1\n"
            "Albedo=pbr/vehicles/wolf_details/albedo\n";

        const std::vector<PbrMaterialSpec> specs = ParsePbrManifestText(manifest);
        EXPECT(specs.size() == 5u);

        std::vector<PbrMaterialSpec> hummerCands = {specs[0], specs[1]};
        const PbrMaterialSpec* hTemp = MatchPbrMaterialSpec(hummerCands, "temperate", 0u, false);
        const PbrMaterialSpec* hWint = MatchPbrMaterialSpec(hummerCands, "winter", 0u, false);
        const PbrMaterialSpec* hDes  = MatchPbrMaterialSpec(hummerCands, "wueste", 0u, false);
        EXPECT(hTemp && hTemp->id == "hummer_body");
        EXPECT(hWint && hWint->id == "hummer_winter");
        EXPECT(hDes  && hDes->id == "hummer_body"); // fallback to wildcard biome

        std::vector<PbrMaterialSpec> units1Cands = {specs[2]};
        const uint32_t uralHash = HashModelTagAscii("ural", 4u);
        const uint32_t hindHash = HashModelTagAscii("hind", 4u);
        EXPECT(MatchPbrMaterialSpec(units1Cands, "temperate", uralHash, true) != nullptr);
        EXPECT(MatchPbrMaterialSpec(units1Cands, "temperate", hindHash, true) == nullptr);
        EXPECT(MatchPbrMaterialSpec(units1Cands, "temperate", 0u, true) == nullptr);

        std::vector<PbrMaterialSpec> wolfCands = {specs[3], specs[4]};
        const PbrMaterialSpec* w0 = MatchPbrMaterialSpec(wolfCands, "temperate", 0u, false);
        const PbrMaterialSpec* w1 = MatchPbrMaterialSpec(wolfCands, "temperate", 0u, true);
        EXPECT(w0 && w0->id == "wolf_opaque");
        EXPECT(w1 && w1->id == "wolf_cutout");
    }

    // 3. Headless WARP end-to-end test: retail surface vs PBR override (BC5 normal + RGBA albedo + ORM)
    //    and clean HdContent=0 / F9 vanillaOverride bypass.
    {
        std::error_code ec;
        const auto tempDir = MakeUniqueTempDir(L"s6_pbr_warp");
        const auto pbrDir = tempDir / L"bw_assets" / L"pbr" / L"test_veh";
        std::filesystem::create_directories(pbrDir, ec);

        // Write bright blue 4x4 PNG albedo (distinct from red retail surface), flat normal, and ORM.
        auto makeSolidPng = [](uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
            std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
            for (size_t i = 0u; i < static_cast<size_t>(w) * h; ++i) {
                rgba[i * 4u + 0u] = r;
                rgba[i * 4u + 1u] = g;
                rgba[i * 4u + 2u] = b;
                rgba[i * 4u + 3u] = a;
            }
            return EncodeTestRgbaPng(w, h, rgba);
        };
        const std::vector<uint8_t> blueAlbedoPng = makeSolidPng(4u, 4u, 30u, 110u, 235u, 255u);
        const std::vector<uint8_t> flatNormalPng = makeSolidPng(4u, 4u, 128u, 128u, 255u, 255u);
        const std::vector<uint8_t> ormPng = makeSolidPng(4u, 4u, 255u, 180u, 20u, 255u);
        auto writeFile = [](const std::filesystem::path& p, const std::vector<uint8_t>& data) {
            std::ofstream ofs(p, std::ios::binary);
            ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        };
        writeFile(pbrDir / L"albedo.png", blueAlbedoPng);
        writeFile(pbrDir / L"normal.png", flatNormalPng);
        writeFile(pbrDir / L"orm.png", ormPng);
        {
            std::ofstream ofs(tempDir / L"bw_assets" / L"pbr" / L"materials.ini", std::ios::binary);
            ofs << "[material.test_hummer]\n"
                << "Texture=hummer.png\n"
                << "Albedo=pbr/test_veh/albedo\n"
                << "Normal=pbr/test_veh/normal\n"
                << "Orm=pbr/test_veh/orm\n"
                << "NormalStrength=1.0\n"
                << "FlipNormalY=1\n"
                << "RoughScale=1.0\n"
                << "MetalScale=1.0\n"
                << "AoStrength=0.8\n";
        }

        bw::dx7::IDirectDraw7* dd7 = nullptr;
        EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
        if (dd7) {
            auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
            D3D11BackendOptions opts{};
            opts.forceWarp = true;
            opts.debugLayer = false;
            opts.overrideVSync = true;
            opts.vsyncValue = false;
            ddImpl->ConfigureD3D11Backend(opts);

            D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
            EXPECT(backend != nullptr && backend->IsInitialized() && backend->ArePbrShadersReady());
            if (backend) {
                backend->SetAssetBaseDirOverride(true, tempDir.wstring());

                // Create a 32x32 render target and a 4x4 red retail texture tagged "textures\units\hummer.png".
                bw::dx7::DDSURFACEDESC2 rtDesc{};
                rtDesc.dwSize = sizeof(rtDesc);
                rtDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                rtDesc.dwWidth = 32u;
                rtDesc.dwHeight = 32u;
                rtDesc.ddsCaps.dwCaps = kDDSCAPS_3DDEVICE | kDDSCAPS_OFFSCREENPLAIN;
                rtDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
                bw::dx7::IDirectDrawSurface7* rtSurf = nullptr;
                EXPECT(dd7->CreateSurface(&rtDesc, &rtSurf, nullptr) == kDD_OK && rtSurf != nullptr);

                bw::dx7::DDSURFACEDESC2 texDesc{};
                texDesc.dwSize = sizeof(texDesc);
                texDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                texDesc.dwWidth = 4u;
                texDesc.dwHeight = 4u;
                texDesc.ddsCaps.dwCaps = kDDSCAPS_TEXTURE;
                texDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
                bw::dx7::IDirectDrawSurface7* retailTex = nullptr;
                EXPECT(dd7->CreateSurface(&texDesc, &retailTex, nullptr) == kDD_OK && retailTex != nullptr);

                if (rtSurf && retailTex) {
                    bw::dx7::DDBLTFX redFill{};
                    redFill.dwSize = sizeof(redFill);
                    redFill.dwFillColor = 0xFFFF2020u; // bright red retail texture
                    EXPECT(retailTex->Blt(nullptr, nullptr, nullptr, kDDBLT_COLORFILL | kDDBLT_WAIT, &redFill) == kDD_OK);

                    // Tag surface via Bridge ABI v4 helper and verify parsed (key, biome).
                    TagBridgeTextureSurface(retailTex, "Textures\\Winter\\Units\\Hummer.PNG");
                    Dx7Surface* retailImpl = Dx7Surface::FromInterface(retailTex);
                    std::string tagKey, tagBiome;
                    EXPECT(retailImpl->GetTextureTag(tagKey, tagBiome));
                    EXPECT(tagKey == "hummer.png" && tagBiome == "winter");

                    ResolvedPbrMaterial resolved{};
                    EXPECT(backend->ResolvePbrMaterialForSurface(retailImpl, 0u, false, resolved));
                    EXPECT(resolved.albedoSrv != nullptr && resolved.normalSrv != nullptr && resolved.ormSrv != nullptr);

                    ID3D11RenderTargetView* rtv = backend->EnsureSurfaceRtv(Dx7Surface::FromInterface(rtSurf));
                    ID3D11ShaderResourceView* retailSrv = backend->SyncSurfaceTexture(retailImpl, false);
                    EXPECT(rtv != nullptr && retailSrv != nullptr);

                    // Build a lit 3D quad facing +Z with directional light from +Z.
                    FfpState st{};
                    ResetLiveFfpState(st, 32u, 32u);
                    st.viewport = {0u, 0u, 32u, 32u, 0.0f, 1.0f};
                    st.renderStates[kD3DRENDERSTATE_ZENABLE] = kD3DZB_FALSE;
                    st.renderStates[kD3DRENDERSTATE_CULLMODE] = kD3DCULL_NONE;
                    st.renderStates[kD3DRENDERSTATE_LIGHTING] = 1u;
                    st.renderStates[kD3DRENDERSTATE_AMBIENT] = 0xFF555555u;
                    st.material.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
                    st.material.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
                    st.lights[0].dltType = kD3DLIGHT_DIRECTIONAL;
                    st.lights[0].dcvDiffuse = {1.0f, 1.0f, 1.0f, 1.0f};
                    st.lights[0].dcvAmbient = {0.2f, 0.2f, 0.2f, 1.0f};
                    st.lights[0].dvDirection = {0.0f, 0.0f, -1.0f};
                    st.lightSetMask = 1u;
                    st.lightEnabledMask = 1u;

                    NormalizedFfpVertex quad[4]{};
                    const float coords[4][2] = {{-1.0f, -1.0f}, {-1.0f, 1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}};
                    const float uvs[4][2] = {{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}};
                    for (int k = 0; k < 4; ++k) {
                        quad[k].pos[0] = coords[k][0];
                        quad[k].pos[1] = coords[k][1];
                        quad[k].pos[2] = 0.5f;
                        quad[k].pos[3] = 1.0f;
                        quad[k].worldPos[0] = coords[k][0];
                        quad[k].worldPos[1] = coords[k][1];
                        quad[k].worldPos[2] = 0.0f;
                        quad[k].worldNormal[2] = 1.0f;
                        quad[k].diffuse[0] = quad[k].diffuse[1] = quad[k].diffuse[2] = quad[k].diffuse[3] = 1.0f;
                        quad[k].uv0[0] = uvs[k][0];
                        quad[k].uv0[1] = uvs[k][1];
                    }
                    const uint16_t idxs[6] = {0, 1, 2, 2, 1, 3};
                    const DWORD fvf = kD3DFVF_XYZ | kD3DFVF_NORMAL | kD3DFVF_TEX1;

                    CsmTerrainConstants csmCb{};
                    csmCb.sunDirWorld[2] = -1.0f;
                    csmCb.cameraWorldPos[2] = 5.0f;

                    // Draw with PBR -> center pixel must be blue-dominant (from PBR albedo.png) and pbrDrawsRendered == 1.
                    const uint64_t pbrBefore = backend->GetStats().pbrDrawsRendered;
                    EXPECT(backend->DrawFfpPrimitives(
                        st, fvf, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                        quad, 4u, idxs, 6u, rtv, nullptr, retailSrv, nullptr, 0u, &csmCb, -1.0f, &resolved));
                    EXPECT(backend->GetStats().pbrDrawsRendered == pbrBefore + 1u);

                    std::vector<uint8_t> rbPbr;
                    uint32_t rw = 0u, rh = 0u;
                    EXPECT(backend->ReadbackTexture2D(Dx7Surface::FromInterface(rtSurf)->GetGpuTexture(), 0u, rbPbr, rw, rh));
                    const uint8_t* pbrCenter = &rbPbr[(16u * rw + 16u) * 4u];
                    EXPECT(pbrCenter[2] > pbrCenter[0] + 40u); // blue > red

                    // Draw without PBR (Vanilla / HdContent=0) -> center pixel must be red-dominant (retail texture).
                    EXPECT(backend->DrawFfpPrimitives(
                        st, fvf, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                        quad, 4u, idxs, 6u, rtv, nullptr, retailSrv, nullptr, 1u, nullptr, -1.0f, nullptr));
                    EXPECT(backend->GetStats().pbrDrawsRendered == pbrBefore + 1u);

                    std::vector<uint8_t> rbVan;
                    EXPECT(backend->ReadbackTexture2D(Dx7Surface::FromInterface(rtSurf)->GetGpuTexture(), 0u, rbVan, rw, rh));
                    const uint8_t* vanCenter = &rbVan[(16u * rw + 16u) * 4u];
                    EXPECT(vanCenter[0] > vanCenter[2] + 40u); // red > blue

                    // Brightness parity regression test: identical dusty matte gray surface (rough=235/255, metal=0)
                    // under typical SoA daylight (sunDiff=0.65, ambient=0.45, NdotL=0.70) must match FFP midtones
                    // rather than collapsing -25%..-35% darker due to separate gamma linearization + /PI.
                    const std::vector<uint8_t> grayAlbedoPng = makeSolidPng(4u, 4u, 80u, 80u, 80u, 255u);
                    const std::vector<uint8_t> dustyOrmPng   = makeSolidPng(4u, 4u, 255u, 235u, 0u, 255u);
                    writeFile(pbrDir / L"albedo_gray.png", grayAlbedoPng);
                    writeFile(pbrDir / L"orm_dusty.png", dustyOrmPng);
                    {
                        std::ofstream ofs(tempDir / L"bw_assets" / L"pbr" / L"materials.ini", std::ios::binary | std::ios::app);
                        ofs << "\n[material.test_parity]\n"
                            << "Texture=parity_gray.png\n"
                            << "Albedo=pbr/test_veh/albedo_gray\n"
                            << "Normal=pbr/test_veh/normal\n"
                            << "Orm=pbr/test_veh/orm_dusty\n"
                            << "NormalStrength=1.0\n"
                            << "FlipNormalY=1\n"
                            << "RoughScale=1.0\n"
                            << "MetalScale=1.0\n"
                            << "AoStrength=0.6\n";
                    }

                    bw::dx7::IDirectDrawSurface7* grayRetailTex = nullptr;
                    EXPECT(dd7->CreateSurface(&texDesc, &grayRetailTex, nullptr) == kDD_OK && grayRetailTex != nullptr);
                    if (grayRetailTex) {
                        bw::dx7::DDBLTFX grayFill{};
                        grayFill.dwSize = sizeof(grayFill);
                        grayFill.dwFillColor = 0xFF505050u; // exact (80, 80, 80) sRGB
                        EXPECT(grayRetailTex->Blt(nullptr, nullptr, nullptr, kDDBLT_COLORFILL | kDDBLT_WAIT, &grayFill) == kDD_OK);
                        TagBridgeTextureSurface(grayRetailTex, "Textures\\Units\\parity_gray.png");
                        Dx7Surface* grayImpl = Dx7Surface::FromInterface(grayRetailTex);
                        ID3D11ShaderResourceView* grayRetailSrv = backend->SyncSurfaceTexture(grayImpl, false);
                        EXPECT(grayRetailSrv != nullptr);

                        // Reset PBR registry cache via base-dir flip so appended materials.ini loads immediately.
                        backend->SetAssetBaseDirOverride(false, L"");
                        backend->SetAssetBaseDirOverride(true, tempDir.wstring());

                        ResolvedPbrMaterial parityMat{};
                        EXPECT(backend->ResolvePbrMaterialForSurface(grayImpl, 0u, false, parityMat));

                        FfpState stDay = st;
                        stDay.renderStates[kD3DRENDERSTATE_AMBIENT] = 0xFF737373u; // ~0.45
                        stDay.lights[0].dcvDiffuse = {0.65f, 0.65f, 0.65f, 1.0f};
                        stDay.lights[0].dcvAmbient = {0.0f, 0.0f, 0.0f, 1.0f};
                        // Tilted sun so NdotL = 0.70 on +Z roof normal.
                        stDay.lights[0].dvDirection = {0.7141428f, 0.0f, -0.70f};

                        CsmTerrainConstants dayCsm{};
                        dayCsm.sunDirWorld[0] = 0.7141428f;
                        dayCsm.sunDirWorld[1] = 0.0f;
                        dayCsm.sunDirWorld[2] = -0.70f;
                        dayCsm.cameraWorldPos[2] = 5.0f;

                        EXPECT(backend->DrawFfpPrimitives(
                            stDay, fvf, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                            quad, 4u, idxs, 6u, rtv, nullptr, grayRetailSrv, nullptr, 1u, nullptr, -1.0f, nullptr));
                        std::vector<uint8_t> rbFfpGray;
                        EXPECT(backend->ReadbackTexture2D(Dx7Surface::FromInterface(rtSurf)->GetGpuTexture(), 0u, rbFfpGray, rw, rh));
                        const int ffpLum = static_cast<int>(rbFfpGray[(16u * rw + 16u) * 4u + 1u]);

                        EXPECT(backend->DrawFfpPrimitives(
                            stDay, fvf, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                            quad, 4u, idxs, 6u, rtv, nullptr, grayRetailSrv, nullptr, 0u, &dayCsm, -1.0f, &parityMat));
                        std::vector<uint8_t> rbPbrGray;
                        EXPECT(backend->ReadbackTexture2D(Dx7Surface::FromInterface(rtSurf)->GetGpuTexture(), 0u, rbPbrGray, rw, rh));
                        const int pbrLum = static_cast<int>(rbPbrGray[(16u * rw + 16u) * 4u + 1u]);

                        // Dusty matte PBR roof must sit close to FFP (no -30% energy collapse, no blowout).
                        if (!(ffpLum >= 65 && ffpLum <= 80 && pbrLum >= ffpLum - 5 && pbrLum <= ffpLum + 10)) {
                            std::fprintf(stderr, "  [parity debug] ffpLum=%d pbrLum=%d\n", ffpLum, pbrLum);
                        }
                        EXPECT(ffpLum >= 65 && ffpLum <= 80);
                        EXPECT(pbrLum >= ffpLum - 5 && pbrLum <= ffpLum + 10);

                        grayRetailTex->Release();
                    }
                }

                if (retailTex) retailTex->Release();
                if (rtSurf) rtSurf->Release();
            }

            dd7->Release();
        }
        std::filesystem::remove_all(tempDir, ec);
    }

    ResetBridgeState();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

void TestStage56BridgeBlastOpsAndCallbacks() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    ResetBridgeState();
    ClearBlastPersistenceCallbacks(nullptr);

    // 1. Empty drain returns false.
    {
        PendingBlastOps ops{};
        EXPECT(!DrainPendingBlastOps(ops));
        EXPECT(!ops.hasClear);
        EXPECT(!ops.hasBounds);
        EXPECT(ops.stamps.empty());
    }

    // 2. Map bounds validation (16..16384 finite only).
    {
        const float nanVal = std::numeric_limits<float>::quiet_NaN();
        const float infVal = std::numeric_limits<float>::infinity();
        SetBridgeMapBounds(0.0f, 256.0f);
        SetBridgeMapBounds(15.9f, 256.0f);
        SetBridgeMapBounds(256.0f, 16384.5f);
        SetBridgeMapBounds(-100.0f, 256.0f);
        SetBridgeMapBounds(nanVal, 256.0f);
        SetBridgeMapBounds(256.0f, infVal);

        PendingBlastOps ops{};
        EXPECT(!DrainPendingBlastOps(ops));

        SetBridgeMapBounds(16.0f, 16384.0f);
        EXPECT(DrainPendingBlastOps(ops));
        EXPECT(!ops.hasClear);
        EXPECT(ops.hasBounds);
        EXPECT(std::fabs(ops.worldWidth - 16.0f) < 1e-5f);
        EXPECT(std::fabs(ops.worldHeight - 16384.0f) < 1e-5f);
        EXPECT(ops.stamps.empty());
        // Consumed atomically.
        EXPECT(!DrainPendingBlastOps(ops));
    }

    // 3. Stamp submission validation, clamping, flag masking, per-call cap, and queue cap.
    {
        const float nanVal = std::numeric_limits<float>::quiet_NaN();
        const float infVal = std::numeric_limits<float>::infinity();
        SubmitBridgeBlastStamps(nullptr, 5u);
        BwDx7BlastStamp mixed[] = {
            {{10.0f, 20.0f}, 3.5f, 1.8f, 11u, 0xFFFFu},       // valid -> strength clamped to 1.0, flags masked to 1
            {{nanVal, 20.0f}, 3.5f, 0.8f, 12u, 0u},           // drop: NaN pos
            {{10.0f, infVal}, 3.5f, 0.8f, 13u, 0u},           // drop: Inf pos
            {{10.0f, 20.0f}, 0.0f, 0.8f, 14u, 0u},            // drop: radius <= 0
            {{10.0f, 20.0f}, -2.0f, 0.8f, 15u, 0u},           // drop: radius < 0
            {{10.0f, 20.0f}, 2.0f, 0.0f, 16u, 0u},            // drop: strength <= 0
            {{10.0f, 20.0f}, 2.0f, nanVal, 17u, 0u},          // drop: NaN strength
            {{30.0f, 40.0f}, 2.5f, 0.6f, 18u, 0u},            // valid -> blast (flags == 0)
        };
        SubmitBridgeBlastStamps(mixed, 0u);
        PendingBlastOps ops{};
        EXPECT(!DrainPendingBlastOps(ops));

        SubmitBridgeBlastStamps(mixed, static_cast<uint32_t>(std::size(mixed)));
        // BeginBridgeFrame MUST NOT wipe unconsumed blast ops!
        BeginBridgeFrame();

        EXPECT(DrainPendingBlastOps(ops));
        EXPECT(!ops.hasClear);
        EXPECT(!ops.hasBounds);
        EXPECT(ops.stamps.size() == 2u);
        if (ops.stamps.size() == 2u) {
            EXPECT(std::fabs(ops.stamps[0].pos[0] - 10.0f) < 1e-5f);
            EXPECT(std::fabs(ops.stamps[0].strength - 1.0f) < 1e-5f);
            EXPECT(ops.stamps[0].seed == 11u);
            EXPECT(ops.stamps[0].flags == kBlastStampFlagFire);
            EXPECT(std::fabs(ops.stamps[1].pos[0] - 30.0f) < 1e-5f);
            EXPECT(std::fabs(ops.stamps[1].strength - 0.6f) < 1e-5f);
            EXPECT(ops.stamps[1].seed == 18u);
            EXPECT(ops.stamps[1].flags == 0u);
        }

        // Single call capped at kMaxSubmittedBlastStampsPerCall (128).
        std::vector<BwDx7BlastStamp> batch(200u, BwDx7BlastStamp{{5.0f, 5.0f}, 2.0f, 0.5f, 1u, 0u});
        SubmitBridgeBlastStamps(batch.data(), static_cast<uint32_t>(batch.size()));
        EXPECT(DrainPendingBlastOps(ops));
        EXPECT(ops.stamps.size() == kMaxSubmittedBlastStampsPerCall);

        // Total queue capped at kMaxPendingBlastStamps (2048).
        for (uint32_t call = 0u; call < 25u; ++call) {
            SubmitBridgeBlastStamps(batch.data(), static_cast<uint32_t>(batch.size()));
        }
        EXPECT(DrainPendingBlastOps(ops));
        EXPECT(ops.stamps.size() == kMaxPendingBlastStamps);
    }

    // 4. Causal ordering: ClearBridgeBlastMask discards older stamps while preserving
    //    subsequent stamps and map bounds, and ResetBridgeState wipes all pending ops.
    {
        BwDx7BlastStamp oldStamp{{1.0f, 1.0f}, 2.0f, 0.8f, 100u, 0u};
        BwDx7BlastStamp newStamp{{9.0f, 9.0f}, 3.0f, 0.9f, 200u, kBlastStampFlagFire};
        SetBridgeMapBounds(256.0f, 320.0f);
        SubmitBridgeBlastStamps(&oldStamp, 1u);
        ClearBridgeBlastMask();
        SubmitBridgeBlastStamps(&newStamp, 1u);
        BeginBridgeFrame();

        PendingBlastOps ops{};
        EXPECT(DrainPendingBlastOps(ops));
        EXPECT(ops.hasClear);
        EXPECT(ops.hasBounds);
        EXPECT(std::fabs(ops.worldWidth - 256.0f) < 1e-5f);
        EXPECT(std::fabs(ops.worldHeight - 320.0f) < 1e-5f);
        EXPECT(ops.stamps.size() == 1u);
        if (ops.stamps.size() == 1u) {
            EXPECT(ops.stamps[0].seed == 200u);
        }

        // ResetBridgeState clears pending ops cleanly.
        SetBridgeMapBounds(512.0f, 512.0f);
        ClearBridgeBlastMask();
        SubmitBridgeBlastStamps(&newStamp, 1u);
        ResetBridgeState();
        EXPECT(!DrainPendingBlastOps(ops));
    }

    // 5. Save/Load persistence callback registration and dispatch.
    {
        EXPECT(!SaveBridgeBlastMask(L"test.bwscorch"));
        EXPECT(!LoadBridgeBlastMask(L"test.bwscorch"));

        struct PersistenceMock {
            int saveCalls = 0;
            int loadCalls = 0;
            std::wstring lastSave;
            std::wstring lastLoad;
            bool saveResult = true;
            bool loadResult = true;
        } mockCtx{};

        auto saveCb = +[](void* ctx, const wchar_t* path) -> bool {
            auto* m = static_cast<PersistenceMock*>(ctx);
            ++m->saveCalls;
            m->lastSave = path ? path : L"";
            return m->saveResult;
        };
        auto loadCb = +[](void* ctx, const wchar_t* path) -> bool {
            auto* m = static_cast<PersistenceMock*>(ctx);
            ++m->loadCalls;
            m->lastLoad = path ? path : L"";
            return m->loadResult;
        };

        SetBlastPersistenceCallbacks(&mockCtx, saveCb, loadCb);

        // Null/empty paths must fail safely without invoking callbacks.
        EXPECT(!SaveBridgeBlastMask(nullptr));
        EXPECT(!SaveBridgeBlastMask(L""));
        EXPECT(!LoadBridgeBlastMask(nullptr));
        EXPECT(!LoadBridgeBlastMask(L""));
        EXPECT(mockCtx.saveCalls == 0 && mockCtx.loadCalls == 0);

        EXPECT(SaveBridgeBlastMask(L"SaveGames\\slot1.sav.bwscorch"));
        EXPECT(mockCtx.saveCalls == 1 && mockCtx.lastSave == L"SaveGames\\slot1.sav.bwscorch");
        EXPECT(LoadBridgeBlastMask(L"SaveGames\\slot1.sav.bwscorch"));
        EXPECT(mockCtx.loadCalls == 1 && mockCtx.lastLoad == L"SaveGames\\slot1.sav.bwscorch");

        mockCtx.saveResult = false;
        mockCtx.loadResult = false;
        EXPECT(!SaveBridgeBlastMask(L"SaveGames\\bad.sav.bwscorch"));
        EXPECT(!LoadBridgeBlastMask(L"SaveGames\\bad.sav.bwscorch"));
        EXPECT(mockCtx.saveCalls == 2 && mockCtx.loadCalls == 2);

        // Mismatched expectedCtx does not clear callbacks.
        int otherCtx = 0;
        ClearBlastPersistenceCallbacks(&otherCtx);
        mockCtx.saveResult = true;
        EXPECT(SaveBridgeBlastMask(L"SaveGames\\still_bound.sav.bwscorch"));
        EXPECT(mockCtx.saveCalls == 3);

        // Matching expectedCtx unregisters cleanly.
        ClearBlastPersistenceCallbacks(&mockCtx);
        EXPECT(!SaveBridgeBlastMask(L"SaveGames\\after_clear.sav.bwscorch"));
        EXPECT(!LoadBridgeBlastMask(L"SaveGames\\after_clear.sav.bwscorch"));
        EXPECT(mockCtx.saveCalls == 3 && mockCtx.loadCalls == 2);
    }

    // 6. Concurrent producer/consumer stress test for mutex safety.
    {
        std::atomic<bool> done{false};
        size_t drainedCount = 0u;
        std::thread producer([&]() {
            for (uint32_t i = 0u; i < 400u; ++i) {
                BwDx7BlastStamp st{{static_cast<float>(i), 10.0f}, 2.0f, 0.8f, i, 0u};
                SubmitBridgeBlastStamps(&st, 1u);
                if ((i % 50u) == 0u) {
                    SetBridgeMapBounds(256.0f, 256.0f);
                }
            }
            done.store(true, std::memory_order_release);
        });
        PendingBlastOps ops{};
        while (!done.load(std::memory_order_acquire)) {
            if (DrainPendingBlastOps(ops)) {
                drainedCount += ops.stamps.size();
            }
        }
        producer.join();
        if (DrainPendingBlastOps(ops)) {
            drainedCount += ops.stamps.size();
        }
        EXPECT(drainedCount == 400u);
    }

    ResetBridgeState();
}

void TestStage56BlastMaskCpuAndPersistence() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    ResetBridgeState();
    const int64_t liveGpuBefore = D3D11Backend::GetLiveGpuResourceCount();

    // 1. IEEE 802.3 CRC-32 standard check vector ("123456789" -> 0xCBF43926).
    {
        const uint8_t checkVec[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
        EXPECT(ComputeCrc32(checkVec, sizeof(checkVec)) == 0xCBF43926u);
        EXPECT(ComputeCrc32(nullptr, 0u) == 0x00000000u);
    }

    // 2. PackBits-RLE pure round-trip & corruption rejection.
    {
        std::vector<uint8_t> enc;
        EncodePackBitsRle(nullptr, 0u, enc);
        EXPECT(enc.empty());
        EXPECT(DecodePackBitsRle(nullptr, 0u, nullptr, 0u));

        auto verifyRoundTrip = [&](const std::vector<uint8_t>& input) {
            std::vector<uint8_t> packed;
            EncodePackBitsRle(input.data(), input.size(), packed);
            EXPECT(!packed.empty());
            std::vector<uint8_t> unpacked(input.size(), 0xAAu);
            EXPECT(DecodePackBitsRle(packed.data(), packed.size(), unpacked.data(), unpacked.size()));
            EXPECT(unpacked == input);
        };

        verifyRoundTrip(std::vector<uint8_t>{42u});
        verifyRoundTrip(std::vector<uint8_t>{7u, 7u});
        verifyRoundTrip(std::vector<uint8_t>(129u, 0xCCu));
        verifyRoundTrip(std::vector<uint8_t>(300u, 0x5Au));

        std::vector<uint8_t> alternating(517u);
        for (size_t i = 0u; i < alternating.size(); ++i) {
            alternating[i] = static_cast<uint8_t>((i * 37u + 11u) & 0xFFu);
        }
        verifyRoundTrip(alternating);

        std::vector<uint8_t> mixed;
        mixed.insert(mixed.end(), 17u, 0u);
        mixed.push_back(1u);
        mixed.push_back(2u);
        mixed.push_back(3u);
        mixed.insert(mixed.end(), 200u, 255u);
        mixed.push_back(9u);
        mixed.push_back(9u);
        mixed.push_back(10u);
        verifyRoundTrip(mixed);

        // Sparse 1 MiB mask compresses dramatically; dense mask round-trips cleanly.
        std::vector<uint8_t> sparse(kBlastMaskTexelCount, 0u);
        for (size_t i = 1000u; i < 1200u; ++i) sparse[i] = static_cast<uint8_t>(i & 0xFFu);
        std::vector<uint8_t> sparsePacked;
        EncodePackBitsRle(sparse.data(), sparse.size(), sparsePacked);
        EXPECT(sparsePacked.size() < 24000u);
        std::vector<uint8_t> sparseDec(kBlastMaskTexelCount, 0xFFu);
        EXPECT(DecodePackBitsRle(sparsePacked.data(), sparsePacked.size(), sparseDec.data(), sparseDec.size()));
        EXPECT(sparseDec == sparse);

        std::vector<uint8_t> dense(kBlastMaskTexelCount);
        for (size_t i = 0u; i < dense.size(); ++i) {
            dense[i] = static_cast<uint8_t>((i * 131u + (i >> 8u)) & 0xFFu);
        }
        verifyRoundTrip(dense);

        // Corrupt RLE streams rejected cleanly.
        uint8_t outSmall[8]{};
        const uint8_t truncLit[] = {3u, 1u, 2u}; // claims 4 literals, only 2 follow
        EXPECT(!DecodePackBitsRle(truncLit, sizeof(truncLit), outSmall, 4u));
        const uint8_t truncRep[] = {250u};       // claims repeat, missing value byte
        EXPECT(!DecodePackBitsRle(truncRep, sizeof(truncRep), outSmall, 7u));
        const uint8_t overflowRep[] = {240u, 9u}; // repeats 17 bytes into 8-byte dst
        EXPECT(!DecodePackBitsRle(overflowRep, sizeof(overflowRep), outSmall, 8u));
        const uint8_t underflowLit[] = {1u, 10u, 20u}; // only 2 bytes for 4-byte expected dst
        EXPECT(!DecodePackBitsRle(underflowLit, sizeof(underflowLit), outSmall, 4u));
        const uint8_t trailingExtra[] = {1u, 10u, 20u, 0u, 30u}; // 3 bytes for 2-byte dst
        EXPECT(!DecodePackBitsRle(trailingExtra, sizeof(trailingExtra), outSmall, 2u));
    }

    // 3. Dx7BlastMask organic ragged stamp rasterizer, MAX idempotency & bounds handling.
    {
        Dx7BlastMask mask;
        EXPECT(!mask.HasAnyBurn());
        float mw = 0.0f, mh = 0.0f;
        EXPECT(!mask.GetMapBounds(mw, mh));

        // Reject invalid bounds and stamps without valid bounds.
        mask.SetMapBounds(0.0f, 256.0f);
        mask.SetMapBounds(10.0f, 256.0f);
        mask.SetMapBounds(256.0f, 20000.0f);
        mask.SetMapBounds(std::numeric_limits<float>::quiet_NaN(), 256.0f);
        EXPECT(!mask.GetMapBounds(mw, mh));
        BwDx7BlastStamp stCenter{{128.0f, 128.0f}, 8.0f, 1.0f, 0x12345678u, 0u};
        EXPECT(!mask.StampCircle(stCenter));

        mask.SetMapBounds(256.0f, 256.0f);
        EXPECT(mask.GetMapBounds(mw, mh) && mw == 256.0f && mh == 256.0f);

        // Invalid stamps rejected.
        EXPECT(!mask.StampCircle(BwDx7BlastStamp{{128.0f, 128.0f}, 0.0f, 1.0f, 1u, 0u}));
        EXPECT(!mask.StampCircle(BwDx7BlastStamp{{128.0f, 128.0f}, 5.0f, 0.0f, 1u, 0u}));
        EXPECT(!mask.StampCircle(BwDx7BlastStamp{{std::numeric_limits<float>::quiet_NaN(), 128.0f}, 5.0f, 1.0f, 1u, 0u}));
        EXPECT(!mask.HasAnyBurn());

        EXPECT(mask.StampCircle(stCenter));
        EXPECT(mask.HasAnyBurn());

        uint8_t coreVal = 0u;
        uint8_t farVal = 255u;
        EXPECT(mask.SampleWorld(128.0f, 128.0f, coreVal) && coreVal == 255u);
        EXPECT(mask.SampleWorld(128.0f + 1.5f, 128.0f, coreVal) && coreVal == 255u);
        EXPECT(mask.SampleWorld(128.0f + 12.0f, 128.0f, farVal) && farVal == 0u);

        // Verify organic non-circular perimeter variation around ring r = 0.80 * radius.
        uint8_t ringMin = 255u;
        uint8_t ringMax = 0u;
        bool sawMidFalloff = false;
        for (int a = 0; a < 24; ++a) {
            const float ang = static_cast<float>(a) * (6.2831853f / 24.0f);
            const float rx = 128.0f + std::cos(ang) * (8.0f * 0.78f);
            const float ry = 128.0f + std::sin(ang) * (8.0f * 0.78f);
            uint8_t v = 0u;
            EXPECT(mask.SampleWorld(rx, ry, v));
            ringMin = std::min(ringMin, v);
            ringMax = std::max(ringMax, v);
            if (v > 0u && v < 255u) {
                sawMidFalloff = true;
            }
        }
        EXPECT(sawMidFalloff);
        EXPECT(ringMax > ringMin + 12u);

        // MAX blending: re-stamping identical or weaker blast never lowers values.
        std::vector<uint8_t> snapBefore(kBlastMaskTexelCount);
        for (uint32_t y = 0u; y < kBlastMaskSize; ++y) {
            for (uint32_t x = 0u; x < kBlastMaskSize; ++x) {
                snapBefore[static_cast<size_t>(y) * kBlastMaskSize + x] = mask.SampleTexel(x, y);
            }
        }
        EXPECT(mask.StampCircle(stCenter));
        BwDx7BlastStamp stWeaker{{128.0f, 128.0f}, 6.0f, 0.35f, 0x9999u, kBlastStampFlagFire};
        EXPECT(mask.StampCircle(stWeaker));
        for (uint32_t y = 0u; y < kBlastMaskSize; ++y) {
            for (uint32_t x = 0u; x < kBlastMaskSize; ++x) {
                EXPECT(mask.SampleTexel(x, y) >= snapBefore[static_cast<size_t>(y) * kBlastMaskSize + x]);
            }
        }
        EXPECT(mask.SampleWorld(128.0f, 128.0f, coreVal) && coreVal == 255u);

        // Matching bounds within 0.5f preserve mask; materially different bounds clear mask.
        mask.SetMapBounds(256.25f, 255.75f);
        EXPECT(mask.HasAnyBurn());
        EXPECT(mask.SampleWorld(128.0f, 128.0f, coreVal) && coreVal == 255u);

        mask.SetMapBounds(512.0f, 512.0f);
        EXPECT(!mask.HasAnyBurn());
        EXPECT(mask.SampleWorld(128.0f, 128.0f, coreVal) && coreVal == 0u);
    }

    // 4. Atomic .bwscorch sidecar save/load, corruption rejection & empty-mask stale deletion.
    {
        const std::filesystem::path tmpDir =
            std::filesystem::temp_directory_path() / L"bw_s56_sidecar_test";
        std::error_code ec;
        std::filesystem::remove_all(tmpDir, ec);
        std::filesystem::create_directories(tmpDir, ec);
        const std::filesystem::path sidecarPath = tmpDir / L"quicksave.sav.bwscorch";
        const std::filesystem::path tmpFilePath = tmpDir / L"quicksave.sav.bwscorch.tmp";

        Dx7BlastMask writer;
        writer.SetMapBounds(256.0f, 256.0f);
        EXPECT(writer.StampCircle(BwDx7BlastStamp{{64.0f, 96.0f}, 6.0f, 1.0f, 101u, 0u}));
        EXPECT(writer.StampCircle(BwDx7BlastStamp{{190.0f, 150.0f}, 4.5f, 0.75f, 202u, kBlastStampFlagFire}));

        EXPECT(!writer.SaveSidecar(nullptr));
        EXPECT(!writer.SaveSidecar(L""));
        EXPECT(writer.SaveSidecar(sidecarPath.c_str()));
        EXPECT(std::filesystem::exists(sidecarPath));
        EXPECT(!std::filesystem::exists(tmpFilePath));
        const auto fileSize = std::filesystem::file_size(sidecarPath, ec);
        EXPECT(!ec && fileSize > sizeof(BlastSidecarHeader) && fileSize < 65536u);

        Dx7BlastMask reader;
        EXPECT(!reader.LoadSidecar(nullptr));
        EXPECT(!reader.LoadSidecar(L""));
        EXPECT(!reader.LoadSidecar((tmpDir / L"missing.bwscorch").c_str()));
        EXPECT(reader.LoadSidecar(sidecarPath.c_str()));
        EXPECT(reader.HasAnyBurn());
        float rw = 0.0f, rh = 0.0f;
        EXPECT(reader.GetMapBounds(rw, rh) && rw == 256.0f && rh == 256.0f);

        bool exactMatch = true;
        for (uint32_t y = 0u; y < kBlastMaskSize && exactMatch; ++y) {
            for (uint32_t x = 0u; x < kBlastMaskSize; ++x) {
                if (reader.SampleTexel(x, y) != writer.SampleTexel(x, y)) {
                    exactMatch = false;
                    break;
                }
            }
        }
        EXPECT(exactMatch);

        // Read raw bytes of valid sidecar to craft corrupt variants.
        std::vector<uint8_t> rawBytes;
        {
            std::ifstream ifs(sidecarPath, std::ios::binary);
            rawBytes.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
        }
        EXPECT(rawBytes.size() == fileSize);

        auto writeRaw = [](const std::filesystem::path& p, const std::vector<uint8_t>& bytes) {
            std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
            ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        };

        // Bad CRC-32 (flip one payload byte): rejected and leaves existing reader grid untouched.
        {
            std::vector<uint8_t> badCrc = rawBytes;
            badCrc.back() ^= 0x55u;
            const std::filesystem::path badPath = tmpDir / L"bad_crc.bwscorch";
            writeRaw(badPath, badCrc);
            EXPECT(!reader.LoadSidecar(badPath.c_str()));
            EXPECT(reader.HasAnyBurn());
            uint8_t checkCore = 0u;
            EXPECT(reader.SampleWorld(64.0f, 96.0f, checkCore) && checkCore == 255u);
        }

        // Bad magic, bad version, bad width, truncated header, truncated payload.
        {
            std::vector<uint8_t> badMagic = rawBytes;
            badMagic[0] ^= 0xFFu;
            const std::filesystem::path p = tmpDir / L"bad_magic.bwscorch";
            writeRaw(p, badMagic);
            EXPECT(!reader.LoadSidecar(p.c_str()));
        }
        {
            std::vector<uint8_t> badVer = rawBytes;
            BlastSidecarHeader hdr{};
            std::memcpy(&hdr, badVer.data(), sizeof(hdr));
            hdr.version = 99u;
            std::memcpy(badVer.data(), &hdr, sizeof(hdr));
            const std::filesystem::path p = tmpDir / L"bad_ver.bwscorch";
            writeRaw(p, badVer);
            EXPECT(!reader.LoadSidecar(p.c_str()));
        }
        {
            std::vector<uint8_t> badWidth = rawBytes;
            BlastSidecarHeader hdr{};
            std::memcpy(&hdr, badWidth.data(), sizeof(hdr));
            hdr.width = 512u;
            std::memcpy(badWidth.data(), &hdr, sizeof(hdr));
            const std::filesystem::path p = tmpDir / L"bad_width.bwscorch";
            writeRaw(p, badWidth);
            EXPECT(!reader.LoadSidecar(p.c_str()));
        }
        {
            std::vector<uint8_t> truncHdr(rawBytes.begin(), rawBytes.begin() + 20);
            const std::filesystem::path p = tmpDir / L"trunc_hdr.bwscorch";
            writeRaw(p, truncHdr);
            EXPECT(!reader.LoadSidecar(p.c_str()));
        }
        {
            std::vector<uint8_t> truncPay(rawBytes.begin(), rawBytes.end() - 1);
            const std::filesystem::path p = tmpDir / L"trunc_pay.bwscorch";
            writeRaw(p, truncPay);
            EXPECT(!reader.LoadSidecar(p.c_str()));
        }

        // Empty mask deletes pre-existing stale sidecar and returns true even when absent.
        writer.Clear();
        EXPECT(!writer.HasAnyBurn());
        EXPECT(writer.SaveSidecar(sidecarPath.c_str()));
        EXPECT(!std::filesystem::exists(sidecarPath));
        EXPECT(writer.SaveSidecar(sidecarPath.c_str()));

        std::filesystem::remove_all(tmpDir, ec);
    }

    // 5. D3D11Backend bridge callback causal ordering (f1), dirty-rect vs full upload,
    //    device-reset CPU grid preservation, and FL 10_0 shader compilation parity.
    {
        const std::filesystem::path tmpDir =
            std::filesystem::temp_directory_path() / L"bw_s56_backend_test";
        std::error_code ec;
        std::filesystem::remove_all(tmpDir, ec);
        std::filesystem::create_directories(tmpDir, ec);
        const std::filesystem::path sidecarPath = tmpDir / L"slot1.sav.bwscorch";

        {
            D3D11Backend backend;
            D3D11BackendOptions opts{};
            opts.forceWarp = true;
            opts.overrideVSync = true;
            opts.vsyncValue = false;
            EXPECT(backend.Initialize(opts));
            EXPECT(backend.GetBlastMask().HasGpuResources());

            // Causal test A: submit bounds + stamp via bridge and immediately SaveBridgeBlastMask
            // BEFORE any frame renders -> callback MUST drain pending ops before saving.
            SetBridgeMapBounds(128.0f, 128.0f);
            BwDx7BlastStamp stA{{40.0f, 60.0f}, 5.0f, 1.0f, 777u, 0u};
            SubmitBridgeBlastStamps(&stA, 1u);
            EXPECT(SaveBridgeBlastMask(sidecarPath.c_str()));
            EXPECT(std::filesystem::exists(sidecarPath));
            uint8_t vA = 0u;
            EXPECT(backend.GetBlastMask().SampleWorld(40.0f, 60.0f, vA) && vA == 255u);

            // Initial sync performs 1 full upload; stamping a second blast performs a dirty-rect upload.
            EXPECT(backend.DrainAndSyncBlastMask());
            EXPECT(backend.GetBlastMask().GetGpuFullUploadCount() == 1u);
            EXPECT(backend.GetBlastMask().GetGpuDirtyUploadCount() == 0u);

            BwDx7BlastStamp stB{{90.0f, 90.0f}, 4.0f, 0.9f, 888u, 0u};
            SubmitBridgeBlastStamps(&stB, 1u);
            EXPECT(backend.DrainAndSyncBlastMask());
            EXPECT(backend.GetBlastMask().GetGpuFullUploadCount() == 1u);
            EXPECT(backend.GetBlastMask().GetGpuDirtyUploadCount() == 1u);

            // Causal test B: queue ClearBridgeBlastMask() right before LoadBridgeBlastMask()
            // (matching LoadMission sequence) -> Clear MUST be consumed BEFORE LoadSidecar,
            // so the loaded mask survives the next DrainAndSyncBlastMask()!
            ClearBridgeBlastMask();
            EXPECT(LoadBridgeBlastMask(sidecarPath.c_str()));
            EXPECT(backend.DrainAndSyncBlastMask());
            EXPECT(backend.GetBlastMask().HasAnyBurn());
            uint8_t vAfterLoad = 0u;
            uint8_t vRemovedB = 255u;
            EXPECT(backend.GetBlastMask().SampleWorld(40.0f, 60.0f, vAfterLoad) && vAfterLoad == 255u);
            EXPECT(backend.GetBlastMask().SampleWorld(90.0f, 90.0f, vRemovedB) && vRemovedB == 0u);

            // Device-reset preservation: Shutdown releases GPU resources (0 refcount) while
            // keeping the CPU grid & bounds intact; re-Initialize re-uploads full grid automatically.
            const uint64_t fullBeforeReset = backend.GetBlastMask().GetGpuFullUploadCount();
            backend.Shutdown();
            EXPECT(backend.GetLastShutdownDeviceRefCount() == 0u);
            EXPECT(!backend.GetBlastMask().HasGpuResources());
            EXPECT(backend.GetBlastMask().HasAnyBurn());
            uint8_t vPreserved = 0u;
            EXPECT(backend.GetBlastMask().SampleWorld(40.0f, 60.0f, vPreserved) && vPreserved == 255u);

            // After Shutdown, persistence callbacks must be cleared cleanly.
            EXPECT(!LoadBridgeBlastMask(sidecarPath.c_str()));

            EXPECT(backend.Initialize(opts));
            EXPECT(backend.GetBlastMask().HasGpuResources());
            EXPECT(backend.DrainAndSyncBlastMask());
            EXPECT(backend.GetBlastMask().GetGpuFullUploadCount() == fullBeforeReset + 1u);

            // Causal test C: queue ClearBridgeBlastMask() then immediately SaveBridgeBlastMask()
            // -> drains Clear -> deletes stale sidecar on disk!
            ClearBridgeBlastMask();
            EXPECT(SaveBridgeBlastMask(sidecarPath.c_str()));
            EXPECT(!std::filesystem::exists(sidecarPath));

            backend.Shutdown();
            EXPECT(backend.GetLastShutdownDeviceRefCount() == 0u);
        }

        // Feature Level 10_0 (ps_4_0) shader compilation parity check (zero warnings/errors).
        {
            const std::filesystem::path fl100LogPath = tmpDir / L"fl100_init.log";
            bw::Logger::Init(fl100LogPath);
            D3D11Backend backend100;
            D3D11BackendOptions opts100{};
            opts100.forceWarp = true;
            opts100.forceFeatureLevel100 = true;
            opts100.overrideVSync = true;
            opts100.vsyncValue = false;
            EXPECT(backend100.Initialize(opts100));
            EXPECT(backend100.GetFeatureLevel() == D3D_FEATURE_LEVEL_10_0);
            EXPECT(backend100.AreFfpShadersReady());
            EXPECT(backend100.AreGrassShadersReady());
            EXPECT(backend100.GetBlastMask().HasGpuResources());
            backend100.Shutdown();
            EXPECT(backend100.GetLastShutdownDeviceRefCount() == 0u);
            bw::Logger::Shutdown();
            const std::string logText = ReadTextFile(fl100LogPath);
            EXPECT(logText.find("[ERROR]") == std::string::npos);
            EXPECT(!ContainsEmDash(logText));
        }

        std::filesystem::remove_all(tmpDir, ec);
    }

    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == liveGpuBefore);
    ResetBridgeState();
}

void TestStage56BlastCutoutAndScorchWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;
    using bw::dx7::IDirectDraw7;
    using bw::dx7::IDirect3D7;
    using bw::dx7::IDirectDrawSurface7;
    using bw::dx7::IDirect3DDevice7;
    using bw::dx7::DDSURFACEDESC2;
    using bw::dx7::D3DMATRIX;
    using bw::dx7::D3DVIEWPORT7;
    using bw::dx7::D3DLIGHT7;

    ResetBridgeState();
    const int64_t liveGpuBefore = D3D11Backend::GetLiveGpuResourceCount();
    const int64_t liveDevBefore = Dx7Direct3DDevice::GetLiveDeviceCount();

    const std::filesystem::path tmpDir =
        std::filesystem::temp_directory_path() / L"bw_s56_warp_test";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    std::filesystem::create_directories(tmpDir, ec);

    IDirectDraw7* dd = nullptr;
    EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd), kIID_IDirectDraw7, nullptr) == kDD_OK);
    auto* ddImpl = static_cast<Dx7DirectDraw*>(dd);
    EXPECT(ddImpl != nullptr);
    if (!ddImpl) {
        if (dd) dd->Release();
        std::filesystem::remove_all(tmpDir, ec);
        return;
    }

    D3D11BackendOptions opts{};
    opts.forceWarp = true;
    opts.overrideVSync = true;
    opts.vsyncValue = false;
    ddImpl->ConfigureD3D11Backend(opts);
    D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
    EXPECT(backend != nullptr && backend->IsInitialized());
    EXPECT(backend != nullptr && backend->AreFfpShadersReady());
    EXPECT(backend != nullptr && backend->AreGrassShadersReady());
    EXPECT(backend != nullptr && backend->GetBlastMask().HasGpuResources());

    constexpr uint32_t kW = 128u;
    constexpr uint32_t kH = 128u;

    IDirect3D7* d3d = nullptr;
    EXPECT(dd->QueryInterface(kIID_IDirect3D7, reinterpret_cast<void**>(&d3d)) == kDD_OK);

    auto makeRtSurface = [&](uint32_t w, uint32_t h, bool withZ, IDirectDrawSurface7*& outRt, IDirectDrawSurface7*& outZ) {
        outRt = nullptr;
        outZ = nullptr;
        DDSURFACEDESC2 rtDesc{};
        rtDesc.dwSize = sizeof(rtDesc);
        rtDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        rtDesc.ddsCaps.dwCaps = kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_3DDEVICE | kDDSCAPS_VIDEOMEMORY;
        rtDesc.dwWidth = w;
        rtDesc.dwHeight = h;
        rtDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
        EXPECT(dd->CreateSurface(&rtDesc, &outRt, nullptr) == kDD_OK);
        if (withZ && outRt) {
            DDSURFACEDESC2 zDesc{};
            zDesc.dwSize = sizeof(zDesc);
            zDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
            zDesc.ddsCaps.dwCaps = kDDSCAPS_ZBUFFER | kDDSCAPS_VIDEOMEMORY;
            zDesc.dwWidth = w;
            zDesc.dwHeight = h;
            zDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::Z24X8);
            EXPECT(dd->CreateSurface(&zDesc, &outZ, nullptr) == kDD_OK);
            EXPECT(outZ && outRt->AddAttachedSurface(outZ) == kDD_OK);
        }
    };

    IDirectDrawSurface7* mainRtIface = nullptr;
    IDirectDrawSurface7* mainZIface = nullptr;
    makeRtSurface(kW, kH, true, mainRtIface, mainZIface);
    auto* mainRt = Dx7Surface::FromInterface(mainRtIface);

    IDirectDrawSurface7* rttIface = nullptr;
    IDirectDrawSurface7* rttZIface = nullptr;
    makeRtSurface(kW, kH, true, rttIface, rttZIface);
    auto* rttRt = Dx7Surface::FromInterface(rttIface);

    auto makeSolidTexture = [&](uint8_t r, uint8_t g, uint8_t b) -> IDirectDrawSurface7* {
        DDSURFACEDESC2 td{};
        td.dwSize = sizeof(td);
        td.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
        td.ddsCaps.dwCaps = kDDSCAPS_TEXTURE;
        td.dwWidth = 16u;
        td.dwHeight = 16u;
        td.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
        IDirectDrawSurface7* surf = nullptr;
        if (dd->CreateSurface(&td, &surf, nullptr) != kDD_OK || !surf) {
            return nullptr;
        }
        DDSURFACEDESC2 lockDesc{};
        lockDesc.dwSize = sizeof(lockDesc);
        if (surf->Lock(nullptr, &lockDesc, kDDLOCK_WAIT, nullptr) == kDD_OK && lockDesc.lpSurface) {
            const DWORD argb = 0xFF000000u | (static_cast<DWORD>(r) << 16u) |
                               (static_cast<DWORD>(g) << 8u) | static_cast<DWORD>(b);
            auto* dst = static_cast<uint8_t*>(lockDesc.lpSurface);
            for (uint32_t y = 0u; y < 16u; ++y) {
                auto* row = reinterpret_cast<DWORD*>(dst + static_cast<size_t>(y) * lockDesc.lPitch);
                for (uint32_t x = 0u; x < 16u; ++x) {
                    row[x] = argb;
                }
            }
            surf->Unlock(nullptr);
        }
        return surf;
    };

    // Retail-calibrated textures:
    // - lushTex:     base_1.png olive (87, 87, 41), V=0.341 -> lush biomeDensity=1.0
    // - craterTex:   krater3.png core (36, 30, 20), V=0.141, S=0.444, H=37.5 -> steppe before fade, suppressed by smoothstep(0.11, 0.19, V)
    // - darkLushTex: base_2.png dark lush (45, 56, 28), V=0.220, S=0.50, H=83.6 -> V>=0.19 preserved 100%
    IDirectDrawSurface7* lushTex = makeSolidTexture(87u, 87u, 41u);
    IDirectDrawSurface7* craterTex = makeSolidTexture(36u, 30u, 20u);
    IDirectDrawSurface7* darkLushTex = makeSolidTexture(45u, 56u, 28u);
    EXPECT(lushTex != nullptr && craterTex != nullptr && darkLushTex != nullptr);

    IDirect3DDevice7* devIface = nullptr;
    EXPECT(d3d && mainRtIface && d3d->CreateDevice(kIID_IDirect3DTnLHalDevice, mainRtIface, &devIface) == kD3D_OK);

    if (backend && devIface && mainRt && rttRt && lushTex && craterTex && darkLushTex) {
        // Use procedural fallback grass (no external file dependency) for deterministic WARP parity.
        backend->SetAssetBaseDirOverride(true, tmpDir.wstring());

        struct TerrainV252 {
            float x, y, z;
            float nx, ny, nz;
            DWORD diffuse;
            float u0, v0;
            float u1, v1;
        };
        static_assert(sizeof(TerrainV252) == 44, "0x252 terrain vertex stride");

        // 8x8 Z-up terrain grid covering [8..24] x [8..24] inside a 32x32 map (center at (16, 16, 0)).
        constexpr int kGridN = 8;
        std::vector<TerrainV252> gridVerts;
        std::vector<uint16_t> gridIndices;
        for (int gy = 0; gy <= kGridN; ++gy) {
            for (int gx = 0; gx <= kGridN; ++gx) {
                const float fx = static_cast<float>(gx) / static_cast<float>(kGridN);
                const float fy = static_cast<float>(gy) / static_cast<float>(kGridN);
                TerrainV252 v{};
                v.x = 8.0f + fx * 16.0f;
                v.y = 8.0f + fy * 16.0f;
                v.z = 0.0f;
                v.nx = 0.0f;
                v.ny = 0.0f;
                v.nz = 1.0f;
                v.diffuse = 0xFFFFFFFFu;
                v.u0 = fx;
                v.v0 = fy;
                v.u1 = fx;
                v.v1 = fy;
                gridVerts.push_back(v);
            }
        }
        for (int gy = 0; gy < kGridN; ++gy) {
            for (int gx = 0; gx < kGridN; ++gx) {
                const uint16_t i0 = static_cast<uint16_t>(gy * (kGridN + 1) + gx);
                const uint16_t i1 = static_cast<uint16_t>(i0 + 1u);
                const uint16_t i2 = static_cast<uint16_t>(i0 + (kGridN + 1));
                const uint16_t i3 = static_cast<uint16_t>(i2 + 1u);
                gridIndices.push_back(i0);
                gridIndices.push_back(i1);
                gridIndices.push_back(i2);
                gridIndices.push_back(i1);
                gridIndices.push_back(i3);
                gridIndices.push_back(i2);
            }
        }

        // Top-down tilted Z-up camera at (16.0, 9.5, 9.5) looking directly at tile center (16.0, 16.0, 0.0).
        auto makeLookAtZUp = [](float ex, float ey, float ez, float tx, float ty, float tz) -> D3DMATRIX {
            float zx = tx - ex, zy = ty - ey, zz = tz - ez;
            const float zInv = 1.0f / std::sqrt(zx * zx + zy * zy + zz * zz);
            zx *= zInv; zy *= zInv; zz *= zInv;

            float xx = -zy, xy = zx, xz = 0.0f;
            const float xInv = 1.0f / std::sqrt(xx * xx + xy * xy + xz * xz);
            xx *= xInv; xy *= xInv; xz *= xInv;

            const float yx = zy * xz - zz * xy;
            const float yy = zz * xx - zx * xz;
            const float yz = zx * xy - zy * xx;

            D3DMATRIX m = MakeIdentityD3DMatrix();
            m.m[0][0] = xx; m.m[0][1] = yx; m.m[0][2] = zx; m.m[0][3] = 0.0f;
            m.m[1][0] = xy; m.m[1][1] = yy; m.m[1][2] = zy; m.m[1][3] = 0.0f;
            m.m[2][0] = xz; m.m[2][1] = yz; m.m[2][2] = zz; m.m[2][3] = 0.0f;
            m.m[3][0] = -(ex * xx + ey * xy + ez * xz);
            m.m[3][1] = -(ex * yx + ey * yy + ez * yz);
            m.m[3][2] = -(ex * zx + ey * zy + ez * zz);
            m.m[3][3] = 1.0f;
            return m;
        };

        D3DMATRIX idMat = MakeIdentityD3DMatrix();
        D3DMATRIX view = makeLookAtZUp(16.0f, 9.5f, 9.5f, 16.0f, 16.0f, 0.0f);
        D3DMATRIX proj{};
        const float yScale = 1.0f / std::tan(3.14159265f / 6.0f);
        const float zNear = 0.5f;
        const float zFar = 100.0f;
        proj.m[0][0] = yScale;
        proj.m[1][1] = yScale;
        proj.m[2][2] = zFar / (zFar - zNear);
        proj.m[2][3] = 1.0f;
        proj.m[3][2] = (-zNear * zFar) / (zFar - zNear);
        const D3DVIEWPORT7 vp{0u, 0u, kW, kH, 0.0f, 1.0f};

        auto countDiffPixelsRoi = [&](
            const std::vector<uint8_t>& a,
            const std::vector<uint8_t>& b,
            uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
            int threshold
        ) -> uint32_t {
            if (a.size() != b.size()) return 0u;
            uint32_t diff = 0u;
            for (uint32_t y = y0; y < y1; ++y) {
                for (uint32_t x = x0; x < x1; ++x) {
                    const size_t i = (static_cast<size_t>(y) * kW + x) * 4u;
                    const int dr = std::abs(static_cast<int>(a[i + 0u]) - static_cast<int>(b[i + 0u]));
                    const int dg = std::abs(static_cast<int>(a[i + 1u]) - static_cast<int>(b[i + 1u]));
                    const int db = std::abs(static_cast<int>(a[i + 2u]) - static_cast<int>(b[i + 2u]));
                    if (dr >= threshold || dg >= threshold || db >= threshold) {
                        ++diff;
                    }
                }
            }
            return diff;
        };

        auto avgLumaRoi = [&](
            const std::vector<uint8_t>& img,
            uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1
        ) -> double {
            double sum = 0.0;
            uint32_t n = 0u;
            for (uint32_t y = y0; y < y1; ++y) {
                for (uint32_t x = x0; x < x1; ++x) {
                    const size_t i = (static_cast<size_t>(y) * kW + x) * 4u;
                    sum += 0.299 * img[i + 0u] + 0.587 * img[i + 1u] + 0.114 * img[i + 2u];
                    ++n;
                }
            }
            return (n > 0u) ? (sum / static_cast<double>(n)) : 0.0;
        };

        auto renderFrame = [&](
            SceneMode sceneMode,
            IDirectDrawSurface7* terrainTex,
            const TerrainConfig& tc,
            bool enableRecorder,
            IDirectDrawSurface7* targetSurf,
            std::vector<uint8_t>& outRgba
        ) {
            ShadowsConfig sc{};
            sc.enabled = false;
            GraphicsConfig gc{};
            gc.ssao = false;
            gc.fxaa = false;
            gc.dynamicLights = enableRecorder; // keeps recorder path active even when GrassQuality == 0
            gc.adaptiveFog = false;
            gc.hdContent = false;

            backend->SetShadowsConfigOverride(true, sc);
            backend->SetGraphicsConfigOverride(true, gc);
            backend->SetTerrainConfigOverride(true, tc);

            SetBridgeSceneMode(static_cast<uint32_t>(sceneMode));
            SetBridgeSimTime(1.0f);

            const bool isRtt = (targetSurf != mainRtIface);
            if (isRtt) {
                EXPECT(devIface->SetRenderTarget(targetSurf, 0u) == kD3D_OK);
            }

            devIface->SetTransform(kD3DTRANSFORMSTATE_WORLD, &idMat);
            devIface->SetTransform(kD3DTRANSFORMSTATE_VIEW, &view);
            devIface->SetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj);
            devIface->SetViewport(const_cast<D3DVIEWPORT7*>(&vp));
            devIface->SetRenderState(kD3DRENDERSTATE_CULLMODE, kD3DCULL_NONE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZENABLE, kD3DZB_TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ZWRITEENABLE, TRUE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_ALPHATESTENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_FOGENABLE, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_LIGHTING, FALSE);
            devIface->SetRenderState(kD3DRENDERSTATE_AMBIENT, 0xFF707070u);

            D3DLIGHT7 sun{};
            sun.dltType = kD3DLIGHT_DIRECTIONAL;
            sun.dcvDiffuse = {0.85f, 0.82f, 0.74f, 1.0f};
            sun.dcvAmbient = {0.25f, 0.25f, 0.25f, 1.0f};
            sun.dvDirection = {0.30f, 0.40f, -0.86f};
            devIface->SetLight(0u, &sun);
            devIface->LightEnable(0u, TRUE);

            EXPECT(devIface->BeginScene() == kD3D_OK);
            EXPECT(devIface->Clear(0u, nullptr, kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER, 0xFF101820u, 1.0f, 0u) == kD3D_OK);

            SetBridgePassTag(static_cast<uint32_t>(PassTag::LandscapeTerrain));
            devIface->SetTexture(0u, terrainTex);
            devIface->SetTextureStageState(0u, kD3DTSS_COLOROP, kD3DTOP_MODULATE);
            devIface->SetTextureStageState(0u, kD3DTSS_COLORARG1, kD3DTA_TEXTURE);
            devIface->SetTextureStageState(0u, kD3DTSS_COLORARG2, kD3DTA_DIFFUSE);
            devIface->SetTextureStageState(1u, kD3DTSS_COLOROP, kD3DTOP_DISABLE);
            EXPECT(devIface->DrawIndexedPrimitive(
                kD3DPT_TRIANGLELIST,
                0x252u,
                gridVerts.data(),
                static_cast<DWORD>(gridVerts.size()),
                gridIndices.data(),
                static_cast<DWORD>(gridIndices.size()),
                0u
            ) == kD3D_OK);

            SetBridgePassTag(static_cast<uint32_t>(PassTag::Default));
            if (!isRtt) {
                MarkBridgeWorldGeometryEnd();
                MarkBridgeWorldEnd();
            }
            EXPECT(devIface->EndScene() == kD3D_OK);

            Dx7Surface* readSurf = Dx7Surface::FromInterface(targetSurf);
            uint32_t rw = 0u, rh = 0u;
            EXPECT(readSurf && backend->ReadbackTexture2D(readSurf->GetGpuTexture(), 0u, outRgba, rw, rh));
            EXPECT(rw == kW && rh == kH);

            if (isRtt) {
                EXPECT(devIface->SetRenderTarget(mainRtIface, 0u) == kD3D_OK);
            }
        };

        SetBridgeMapBounds(32.0f, 32.0f);
        ClearBridgeBlastMask();

        TerrainConfig tcBase{};
        tcBase.microDetail = false;
        tcBase.grassQuality = 3u;
        tcBase.grassHeight = 0.55f;
        tcBase.grassDensity = 1.6f;
        tcBase.grassDistance = 80.0f;
        tcBase.grassWind = 0.0f;
        tcBase.grassInteractive = false;
        tcBase.grassBlastCutout = true;
        tcBase.terrainScorchStrength = 0.0f;

        TerrainConfig tcTerrainOnly = tcBase;
        tcTerrainOnly.grassQuality = 0u;

        // Baseline unstamped bare terrain and unstamped grass.
        std::vector<uint8_t> bareTerrainBase;
        std::vector<uint8_t> grassBase;
        renderFrame(SceneMode::Mission, lushTex, tcTerrainOnly, true, mainRtIface, bareTerrainBase);
        renderFrame(SceneMode::Mission, lushTex, tcBase, true, mainRtIface, grassBase);

        const uint32_t baseCenterGrassPx = countDiffPixelsRoi(grassBase, bareTerrainBase, 50u, 50u, 78u, 78u, 8);
        const uint32_t baseOuterGrassPx  = countDiffPixelsRoi(grassBase, bareTerrainBase, 10u, 48u, 26u, 80u, 8);
        EXPECT(baseCenterGrassPx > 120u);
        EXPECT(baseOuterGrassPx > 40u);

        // --- WARP Test (a): Blast grass cutout core + intact outer grass + singed rim ---
        {
            BwDx7BlastStamp centerBlast{{16.0f, 16.0f}, 3.6f, 1.0f, 4242u, 0u};
            SubmitBridgeBlastStamps(&centerBlast, 1u);

            std::vector<uint8_t> grassCutoutFrame;
            renderFrame(SceneMode::Mission, lushTex, tcBase, true, mainRtIface, grassCutoutFrame);

            const uint32_t blastCenterGrassPx = countDiffPixelsRoi(grassCutoutFrame, bareTerrainBase, 50u, 50u, 78u, 78u, 8);
            const uint32_t blastOuterGrassPx  = countDiffPixelsRoi(grassCutoutFrame, bareTerrainBase, 10u, 48u, 26u, 80u, 8);
            const uint32_t outerDeltaPx       = countDiffPixelsRoi(grassCutoutFrame, grassBase, 10u, 48u, 26u, 80u, 4);
            EXPECT(blastCenterGrassPx < baseCenterGrassPx / 4u);
            EXPECT(blastOuterGrassPx == baseOuterGrassPx);
            EXPECT(outerDeltaPx == 0u);

            // Singed rim verification: stamp a medium-strength (0.48) zone across center so
            // rawBlast lands squarely in the singe band [0.15..0.68] without full cutout ->
            // reduces grass coverage AND darkens/shortens surviving tufts vs unstamped baseline.
            ClearBridgeBlastMask();
            BwDx7BlastStamp singeZone{{16.0f, 16.0f}, 4.5f, 0.48f, 9001u, kBlastStampFlagFire};
            SubmitBridgeBlastStamps(&singeZone, 1u);

            std::vector<uint8_t> singeFrame;
            renderFrame(SceneMode::Mission, lushTex, tcBase, true, mainRtIface, singeFrame);
            const uint32_t singeCenterGrassPx = countDiffPixelsRoi(singeFrame, bareTerrainBase, 50u, 50u, 78u, 78u, 8);
            const double baseCenterLuma  = avgLumaRoi(grassBase, 50u, 50u, 78u, 78u);
            const double singeCenterLuma = avgLumaRoi(singeFrame, 50u, 50u, 78u, 78u);
            EXPECT(singeCenterGrassPx > 0u);
            EXPECT(singeCenterGrassPx < baseCenterGrassPx);
            EXPECT(singeCenterLuma < baseCenterLuma - 1.5);
        }

        // --- WARP Test (b): TerrainScorchStrength > 0 vs 0.0 (recorded AND immediate paths) ---
        {
            ClearBridgeBlastMask();
            BwDx7BlastStamp centerBlast{{16.0f, 16.0f}, 3.6f, 1.0f, 4242u, 0u};
            SubmitBridgeBlastStamps(&centerBlast, 1u);

            // TerrainScorchStrength == 0.0 -> bare terrain matches unstamped baseline bit-for-bit.
            std::vector<uint8_t> scorchOffTerrain;
            renderFrame(SceneMode::Mission, lushTex, tcTerrainOnly, true, mainRtIface, scorchOffTerrain);
            EXPECT(scorchOffTerrain == bareTerrainBase);

            // TerrainScorchStrength == 0.6 -> center blast terrain visibly darkened; outer untouched.
            TerrainConfig tcScorchOn = tcTerrainOnly;
            tcScorchOn.terrainScorchStrength = 0.6f;
            std::vector<uint8_t> scorchOnTerrain;
            renderFrame(SceneMode::Mission, lushTex, tcScorchOn, true, mainRtIface, scorchOnTerrain);

            const double baseLuma = avgLumaRoi(bareTerrainBase, 52u, 52u, 76u, 76u);
            const double scorchLuma = avgLumaRoi(scorchOnTerrain, 52u, 52u, 76u, 76u);
            const uint32_t outerScorchDiff = countDiffPixelsRoi(scorchOnTerrain, bareTerrainBase, 10u, 48u, 26u, 80u, 1);
            EXPECT(scorchLuma < baseLuma - 10.0);
            EXPECT(outerScorchDiff == 0u);

            // Immediate path (recorder disabled: all Stage 4/5 effects off) still applies Mission scorch.
            std::vector<uint8_t> immScorchOff;
            std::vector<uint8_t> immScorchOn;
            renderFrame(SceneMode::Mission, lushTex, tcTerrainOnly, false, mainRtIface, immScorchOff);
            renderFrame(SceneMode::Mission, lushTex, tcScorchOn, false, mainRtIface, immScorchOn);
            EXPECT(immScorchOff == bareTerrainBase);
            EXPECT(avgLumaRoi(immScorchOn, 52u, 52u, 76u, 76u) < avgLumaRoi(immScorchOff, 52u, 52u, 76u, 76u) - 10.0);
        }

        // --- WARP Test (c): Static dark crater V~0.14 suppression vs dark lush V~0.22 preservation ---
        {
            ClearBridgeBlastMask();

            TerrainConfig tcNoCutout = tcBase;
            tcNoCutout.grassBlastCutout = false;
            TerrainConfig tcWithCutout = tcBase;
            tcWithCutout.grassBlastCutout = true;

            std::vector<uint8_t> craterBare, craterGrassNoFade, craterGrassWithFade;
            renderFrame(SceneMode::Mission, craterTex, tcTerrainOnly, true, mainRtIface, craterBare);
            renderFrame(SceneMode::Mission, craterTex, tcNoCutout, true, mainRtIface, craterGrassNoFade);
            renderFrame(SceneMode::Mission, craterTex, tcWithCutout, true, mainRtIface, craterGrassWithFade);

            const uint32_t craterGrassBefore = countDiffPixelsRoi(craterGrassNoFade, craterBare, 20u, 20u, 108u, 108u, 5);
            const uint32_t craterGrassAfter  = countDiffPixelsRoi(craterGrassWithFade, craterBare, 20u, 20u, 108u, 108u, 5);
            EXPECT(craterGrassBefore > 150u);
            EXPECT(craterGrassAfter < (craterGrassBefore * 65u) / 100u);

            std::vector<uint8_t> darkLushBare, darkLushNoFade, darkLushWithFade;
            renderFrame(SceneMode::Mission, darkLushTex, tcTerrainOnly, true, mainRtIface, darkLushBare);
            renderFrame(SceneMode::Mission, darkLushTex, tcNoCutout, true, mainRtIface, darkLushNoFade);
            renderFrame(SceneMode::Mission, darkLushTex, tcWithCutout, true, mainRtIface, darkLushWithFade);

            const uint32_t darkLushGrassPx = countDiffPixelsRoi(darkLushWithFade, darkLushBare, 20u, 20u, 108u, 108u, 5);
            EXPECT(darkLushGrassPx > 200u);
            EXPECT(darkLushWithFade == darkLushNoFade);
        }

        // --- WARP Test (d): Vanilla / Bunker / Start / RTT exclusion ---
        {
            ClearBridgeBlastMask();
            BwDx7BlastStamp centerBlast{{16.0f, 16.0f}, 3.6f, 1.0f, 4242u, 0u};
            SubmitBridgeBlastStamps(&centerBlast, 1u);

            TerrainConfig tcFull = tcBase;
            tcFull.terrainScorchStrength = 0.6f;

            // Bunker: zero grass and zero terrain scorch.
            std::vector<uint8_t> bunkerBlasted;
            renderFrame(SceneMode::Bunker, lushTex, tcFull, true, mainRtIface, bunkerBlasted);
            EXPECT(bunkerBlasted == bareTerrainBase);

            // Start menu: zero terrain scorch.
            std::vector<uint8_t> startBlasted;
            renderFrame(SceneMode::Start, lushTex, tcFull, false, mainRtIface, startBlasted);
            EXPECT(startBlasted == bareTerrainBase);

            // RTT target while SceneMode::Mission: zero terrain scorch.
            std::vector<uint8_t> rttBlasted;
            renderFrame(SceneMode::Mission, lushTex, tcFull, false, rttIface, rttBlasted);
            EXPECT(rttBlasted == bareTerrainBase);

#ifdef BW_ENABLE_CAPTURE_AB
            // F9 live vanilla preview AND Dual-Pass Capture Pass A both suppress blast cutout & scorch.
            Dx7CaptureConfig capCfg{};
            capCfg.enabled = true;
            capCfg.outputDir = (tmpDir / L"cap").wstring();
            backend->SetCaptureConfigOverride(true, capCfg);

            backend->GetCaptureController().SetLiveVanillaPreview(true);
            std::vector<uint8_t> vanillaPreviewFrame;
            renderFrame(SceneMode::Mission, lushTex, tcFull, true, mainRtIface, vanillaPreviewFrame);
            EXPECT(vanillaPreviewFrame == bareTerrainBase);
            backend->GetCaptureController().SetLiveVanillaPreview(false);

            backend->GetCaptureController().RequestScreenshot();
            std::vector<uint8_t> passBFrame;
            renderFrame(SceneMode::Mission, lushTex, tcFull, true, mainRtIface, passBFrame);
            backend->GetCaptureController().WaitForPendingWrites();

            std::vector<uint8_t> passAScratch;
            uint32_t sw = 0u, sh = 0u;
            EXPECT(backend->GetCaptureScratchColorTexture() != nullptr);
            EXPECT(backend->ReadbackTexture2D(backend->GetCaptureScratchColorTexture(), 0u, passAScratch, sw, sh));
            EXPECT(sw == kW && sh == kH);
            EXPECT(passAScratch == bareTerrainBase);
            EXPECT(avgLumaRoi(passBFrame, 52u, 52u, 76u, 76u) < avgLumaRoi(passAScratch, 52u, 52u, 76u, 76u) - 10.0);

            backend->SetCaptureConfigOverride(false, Dx7CaptureConfig{});
#endif
        }

        // --- WARP Test (e): Save sidecar -> Clear (restores baseline) -> LoadSidecar (exact pixel parity) ---
        {
            const std::filesystem::path sidecarPath = tmpDir / L"parity.sav.bwscorch";

            TerrainConfig tcFull = tcBase;
            tcFull.terrainScorchStrength = 0.6f;

            ClearBridgeBlastMask();
            std::vector<uint8_t> baselineFull;
            renderFrame(SceneMode::Mission, lushTex, tcFull, true, mainRtIface, baselineFull);

            BwDx7BlastStamp blast1{{16.0f, 16.0f}, 3.6f, 1.0f, 4242u, 0u};
            BwDx7BlastStamp blast2{{13.0f, 18.0f}, 2.2f, 0.85f, 7171u, kBlastStampFlagFire};
            SubmitBridgeBlastStamps(&blast1, 1u);
            SubmitBridgeBlastStamps(&blast2, 1u);

            std::vector<uint8_t> blastedFull;
            renderFrame(SceneMode::Mission, lushTex, tcFull, true, mainRtIface, blastedFull);
            EXPECT(blastedFull != baselineFull);

            EXPECT(SaveBridgeBlastMask(sidecarPath.c_str()));
            EXPECT(std::filesystem::exists(sidecarPath));

            ClearBridgeBlastMask();
            std::vector<uint8_t> clearedFull;
            renderFrame(SceneMode::Mission, lushTex, tcFull, true, mainRtIface, clearedFull);
            EXPECT(clearedFull == baselineFull);

            EXPECT(LoadBridgeBlastMask(sidecarPath.c_str()));
            std::vector<uint8_t> reloadedFull;
            renderFrame(SceneMode::Mission, lushTex, tcFull, true, mainRtIface, reloadedFull);
            EXPECT(reloadedFull == blastedFull);
        }

        backend->SetAssetBaseDirOverride(false);
        backend->SetTerrainConfigOverride(false, TerrainConfig{});
        backend->SetGraphicsConfigOverride(false, GraphicsConfig{});
        backend->SetShadowsConfigOverride(false, ShadowsConfig{});
    }

    if (devIface) devIface->Release();
    if (darkLushTex) darkLushTex->Release();
    if (craterTex) craterTex->Release();
    if (lushTex) lushTex->Release();
    if (rttZIface) rttZIface->Release();
    if (rttIface) rttIface->Release();
    if (mainZIface) mainZIface->Release();
    if (mainRtIface) mainRtIface->Release();
    if (d3d) d3d->Release();
    if (dd) dd->Release();

    std::filesystem::remove_all(tmpDir, ec);
    EXPECT(Dx7Direct3DDevice::GetLiveDeviceCount() == liveDevBefore);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == liveGpuBefore);
    ResetBridgeState();
}

void TestStage7WindowParallaxManifestAndWarp() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    static_assert(sizeof(PbrMaterialConstants) == 96, "PbrMaterialConstants must be 96 bytes");
    static_assert(sizeof(PbrMaterialConstants) % 16 == 0, "PbrMaterialConstants must be 16-byte aligned");
    static_assert(kPbrFlagWindowParallax == (1u << 6), "kPbrFlagWindowParallax bit check");

    const int64_t baselineLive = Dx7Surface::GetLiveSurfaceCount();
    const int64_t baselineGpu = D3D11Backend::GetLiveGpuResourceCount();

    // 1. Manifest parsing, defaults, range clamping, and NaN/Inf resilience for all 5 WindowParallax keys.
    {
        const std::string manifest =
            "[material.defaults]\n"
            "Texture=bldg_default.png\n"
            "Albedo=pbr/buildings/default/albedo\n"
            "\n"
            "[material.custom]\n"
            "Texture=bldg_custom.png\n"
            "Albedo=pbr/buildings/custom/albedo\n"
            "WindowParallax=1\n"
            "WindowDepth=3.5\n"
            "WindowRoomSize=4.25\n"
            "WindowGlassRough=0.18\n"
            "WindowNightGlow=0.85\n"
            "\n"
            "[material.clamp_low]\n"
            "Texture=bldg_low.png\n"
            "Albedo=pbr/buildings/low/albedo\n"
            "WindowParallax=true\n"
            "WindowDepth=0.01\n"
            "WindowRoomSize=0.25\n"
            "WindowGlassRough=0.001\n"
            "WindowNightGlow=-2.0\n"
            "\n"
            "[material.clamp_high]\n"
            "Texture=bldg_high.png\n"
            "Albedo=pbr/buildings/high/albedo\n"
            "WindowParallax=yes\n"
            "WindowDepth=25.0\n"
            "WindowRoomSize=99.0\n"
            "WindowGlassRough=3.0\n"
            "WindowNightGlow=8.5\n"
            "\n"
            "[material.bad_tokens]\n"
            "Texture=bldg_bad.png\n"
            "Albedo=pbr/buildings/bad/albedo\n"
            "WindowParallax=maybe\n"
            "WindowDepth=nan\n"
            "WindowRoomSize=inf\n"
            "WindowGlassRough=-inf\n"
            "WindowNightGlow=not_a_number\n";

        const std::vector<PbrMaterialSpec> specs = ParsePbrManifestText(manifest);
        EXPECT(specs.size() == 5u);
        if (specs.size() == 5u) {
            // Defaults (omitted keys)
            EXPECT(specs[0].windowParallax == false);
            EXPECT(std::fabs(specs[0].windowDepth - 2.2f) < 1.0e-5f);
            EXPECT(std::fabs(specs[0].windowRoomSize - 3.2f) < 1.0e-5f);
            EXPECT(std::fabs(specs[0].windowGlassRough - 0.10f) < 1.0e-5f);
            EXPECT(std::fabs(specs[0].windowNightGlow - 0.35f) < 1.0e-5f);

            // Explicit valid values
            EXPECT(specs[1].windowParallax == true);
            EXPECT(std::fabs(specs[1].windowDepth - 3.5f) < 1.0e-5f);
            EXPECT(std::fabs(specs[1].windowRoomSize - 4.25f) < 1.0e-5f);
            EXPECT(std::fabs(specs[1].windowGlassRough - 0.18f) < 1.0e-5f);
            EXPECT(std::fabs(specs[1].windowNightGlow - 0.85f) < 1.0e-5f);

            // Lower-bound clamping
            EXPECT(specs[2].windowParallax == true);
            EXPECT(std::fabs(specs[2].windowDepth - 0.2f) < 1.0e-5f);
            EXPECT(std::fabs(specs[2].windowRoomSize - 1.0f) < 1.0e-5f);
            EXPECT(std::fabs(specs[2].windowGlassRough - 0.04f) < 1.0e-5f);
            EXPECT(std::fabs(specs[2].windowNightGlow - 0.0f) < 1.0e-5f);

            // Upper-bound clamping
            EXPECT(specs[3].windowParallax == true);
            EXPECT(std::fabs(specs[3].windowDepth - 6.0f) < 1.0e-5f);
            EXPECT(std::fabs(specs[3].windowRoomSize - 10.0f) < 1.0e-5f);
            EXPECT(std::fabs(specs[3].windowGlassRough - 0.50f) < 1.0e-5f);
            EXPECT(std::fabs(specs[3].windowNightGlow - 2.0f) < 1.0e-5f);

            // Invalid / NaN / Inf fallback to defaults
            EXPECT(specs[4].windowParallax == false);
            EXPECT(std::fabs(specs[4].windowDepth - 2.2f) < 1.0e-5f);
            EXPECT(std::fabs(specs[4].windowRoomSize - 3.2f) < 1.0e-5f);
            EXPECT(std::fabs(specs[4].windowGlassRough - 0.10f) < 1.0e-5f);
            EXPECT(std::fabs(specs[4].windowNightGlow - 0.35f) < 1.0e-5f);
        }
    }

    // 2. Headless WARP tests across both FL 10_1+ (ps_4_1) and FL 10_0 (ps_4_0):
    //    (a) WindowParallax=0 produces identical pixels regardless of orm.a (0 vs 255).
    //    (b) WindowParallax=1 with orm.a=0 leaves the wall/frame half untouched vs baseline.
    //    (c) WindowParallax=1 with orm.a=255 produces distinct parallax interior shift across
    //        two camera view angles plus Fresnel glass reflection under directional sun and
    //        Stage 4 dynamic point light.
    {
        std::error_code ec;
        const auto tempDir = MakeUniqueTempDir(L"s7_win_parallax_warp");
        const auto pbrDir = tempDir / L"bw_assets" / L"pbr" / L"test_bldg";
        std::filesystem::create_directories(pbrDir, ec);

        auto writeFile = [](const std::filesystem::path& p, const std::vector<uint8_t>& data) {
            std::ofstream ofs(p, std::ios::binary);
            ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        };
        auto makeSolidPng = [](uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
            std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
            for (size_t i = 0u; i < static_cast<size_t>(w) * h; ++i) {
                rgba[i * 4u + 0u] = r;
                rgba[i * 4u + 1u] = g;
                rgba[i * 4u + 2u] = b;
                rgba[i * 4u + 3u] = a;
            }
            return EncodeTestRgbaPng(w, h, rgba);
        };
        auto makeSplitOrmPng = [](uint32_t w, uint32_t h) {
            std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
            for (uint32_t y = 0u; y < h; ++y) {
                for (uint32_t x = 0u; x < w; ++x) {
                    const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
                    rgba[idx + 0u] = 255u; // AO
                    rgba[idx + 1u] = 220u; // Roughness (matte dusty brick)
                    rgba[idx + 2u] = 0u;   // Metallic
                    rgba[idx + 3u] = (x < (w / 2u)) ? 0u : 255u; // Left half = wall (0), Right half = window (255)
                }
            }
            return EncodeTestRgbaPng(w, h, rgba);
        };

        writeFile(pbrDir / L"albedo.png", makeSolidPng(8u, 8u, 195u, 120u, 90u, 255u));
        writeFile(pbrDir / L"normal.png", makeSolidPng(8u, 8u, 128u, 128u, 255u, 255u));
        writeFile(pbrDir / L"orm_split.png", makeSplitOrmPng(64u, 4u));
        writeFile(pbrDir / L"orm_zero.png", makeSolidPng(64u, 4u, 255u, 220u, 0u, 0u));

        {
            std::ofstream ofs(tempDir / L"bw_assets" / L"pbr" / L"materials.ini", std::ios::binary);
            ofs << "[material.bldg_off_split]\n"
                << "Texture=bldg_off_split.png\n"
                << "Albedo=pbr/test_bldg/albedo\n"
                << "Normal=pbr/test_bldg/normal\n"
                << "Orm=pbr/test_bldg/orm_split\n"
                << "WindowParallax=0\n"
                << "\n"
                << "[material.bldg_off_zero]\n"
                << "Texture=bldg_off_zero.png\n"
                << "Albedo=pbr/test_bldg/albedo\n"
                << "Normal=pbr/test_bldg/normal\n"
                << "Orm=pbr/test_bldg/orm_zero\n"
                << "WindowParallax=0\n"
                << "\n"
                << "[material.bldg_on_split]\n"
                << "Texture=bldg_on_split.png\n"
                << "Albedo=pbr/test_bldg/albedo\n"
                << "Normal=pbr/test_bldg/normal\n"
                << "Orm=pbr/test_bldg/orm_split\n"
                << "WindowParallax=1\n"
                << "WindowDepth=2.4\n"
                << "WindowRoomSize=3.2\n"
                << "WindowGlassRough=0.10\n"
                << "WindowNightGlow=0.35\n";
        }

        for (int flPass = 0; flPass < 2; ++flPass) {
            const bool useFl100 = (flPass == 1);
            bw::dx7::IDirectDraw7* dd7 = nullptr;
            EXPECT(CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), kIID_IDirectDraw7, nullptr) == kDD_OK);
            if (!dd7) {
                continue;
            }

            auto* ddImpl = static_cast<Dx7DirectDraw*>(dd7);
            D3D11BackendOptions opts{};
            opts.forceWarp = true;
            opts.debugLayer = false;
            opts.overrideVSync = true;
            opts.vsyncValue = false;
            opts.forceFeatureLevel100 = useFl100;
            ddImpl->ConfigureD3D11Backend(opts);

            D3D11Backend* backend = ddImpl->EnsureD3D11Backend();
            EXPECT(backend != nullptr && backend->IsInitialized() && backend->ArePbrShadersReady());
            if (backend && useFl100) {
                EXPECT(backend->GetFeatureLevel() == D3D_FEATURE_LEVEL_10_0);
            }

            if (backend) {
                backend->SetAssetBaseDirOverride(true, tempDir.wstring());

                constexpr uint32_t kRtW = 64u;
                constexpr uint32_t kRtH = 64u;
                bw::dx7::DDSURFACEDESC2 rtDesc{};
                rtDesc.dwSize = sizeof(rtDesc);
                rtDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                rtDesc.dwWidth = kRtW;
                rtDesc.dwHeight = kRtH;
                rtDesc.ddsCaps.dwCaps = kDDSCAPS_3DDEVICE | kDDSCAPS_OFFSCREENPLAIN;
                rtDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);
                bw::dx7::IDirectDrawSurface7* rtSurf = nullptr;
                EXPECT(dd7->CreateSurface(&rtDesc, &rtSurf, nullptr) == kDD_OK && rtSurf != nullptr);

                bw::dx7::DDSURFACEDESC2 texDesc{};
                texDesc.dwSize = sizeof(texDesc);
                texDesc.dwFlags = kDDSD_CAPS | kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PIXELFORMAT;
                texDesc.dwWidth = 4u;
                texDesc.dwHeight = 4u;
                texDesc.ddsCaps.dwCaps = kDDSCAPS_TEXTURE;
                texDesc.ddpfPixelFormat = MakePixelFormat(PixelFormat::A8R8G8B8);

                bw::dx7::IDirectDrawSurface7* texOffSplit = nullptr;
                bw::dx7::IDirectDrawSurface7* texOffZero = nullptr;
                bw::dx7::IDirectDrawSurface7* texOnSplit = nullptr;
                EXPECT(dd7->CreateSurface(&texDesc, &texOffSplit, nullptr) == kDD_OK && texOffSplit != nullptr);
                EXPECT(dd7->CreateSurface(&texDesc, &texOffZero, nullptr) == kDD_OK && texOffZero != nullptr);
                EXPECT(dd7->CreateSurface(&texDesc, &texOnSplit, nullptr) == kDD_OK && texOnSplit != nullptr);

                if (rtSurf && texOffSplit && texOffZero && texOnSplit) {
                    TagBridgeTextureSurface(texOffSplit, "Textures\\Buildings\\bldg_off_split.png");
                    TagBridgeTextureSurface(texOffZero, "Textures\\Buildings\\bldg_off_zero.png");
                    TagBridgeTextureSurface(texOnSplit, "Textures\\Buildings\\bldg_on_split.png");

                    ResolvedPbrMaterial matOffSplit{};
                    ResolvedPbrMaterial matOffZero{};
                    ResolvedPbrMaterial matOnSplit{};
                    EXPECT(backend->ResolvePbrMaterialForSurface(Dx7Surface::FromInterface(texOffSplit), 0u, false, matOffSplit));
                    EXPECT(backend->ResolvePbrMaterialForSurface(Dx7Surface::FromInterface(texOffZero), 0u, false, matOffZero));
                    EXPECT(backend->ResolvePbrMaterialForSurface(Dx7Surface::FromInterface(texOnSplit), 0u, false, matOnSplit));

                    EXPECT(!matOffSplit.windowParallax);
                    EXPECT(!matOffZero.windowParallax);
                    EXPECT(matOnSplit.windowParallax);
                    EXPECT(std::fabs(matOnSplit.windowDepth - 2.4f) < 1.0e-5f);
                    EXPECT(std::fabs(matOnSplit.windowRoomSize - 3.2f) < 1.0e-5f);
                    EXPECT(std::fabs(matOnSplit.windowGlassRough - 0.10f) < 1.0e-5f);
                    EXPECT(std::fabs(matOnSplit.windowNightGlow - 0.35f) < 1.0e-5f);

                    ID3D11RenderTargetView* rtv = backend->EnsureSurfaceRtv(Dx7Surface::FromInterface(rtSurf));
                    ID3D11ShaderResourceView* dummySrv = backend->SyncSurfaceTexture(Dx7Surface::FromInterface(texOffSplit), false);
                    EXPECT(rtv != nullptr && dummySrv != nullptr);

                    // Vertical building wall in SoA Z-up world space: X in [0..6.4], Y = 0, Z in [0..6.4],
                    // outward normal geomN = (0, -1, 0). Orthographic view maps world (X, 0, Z) to NDC [-1..1]^2.
                    FfpState st{};
                    ResetLiveFfpState(st, kRtW, kRtH);
                    st.viewport = {0u, 0u, kRtW, kRtH, 0.0f, 1.0f};
                    st.world = MakeIdentityD3DMatrix();
                    st.projection = MakeIdentityD3DMatrix();
                    st.view = MakeIdentityD3DMatrix();
                    st.view.m[0][0] = 1.0f / 3.2f; st.view.m[0][1] = 0.0f;        st.view.m[0][2] = 0.0f; st.view.m[0][3] = 0.0f;
                    st.view.m[1][0] = 0.0f;        st.view.m[1][1] = 0.0f;        st.view.m[1][2] = 0.0f; st.view.m[1][3] = 0.0f;
                    st.view.m[2][0] = 0.0f;        st.view.m[2][1] = 1.0f / 3.2f; st.view.m[2][2] = 0.0f; st.view.m[2][3] = 0.0f;
                    st.view.m[3][0] = -1.0f;       st.view.m[3][1] = -1.0f;       st.view.m[3][2] = 0.5f; st.view.m[3][3] = 1.0f;

                    st.renderStates[kD3DRENDERSTATE_ZENABLE] = kD3DZB_FALSE;
                    st.renderStates[kD3DRENDERSTATE_CULLMODE] = kD3DCULL_NONE;
                    st.renderStates[kD3DRENDERSTATE_LIGHTING] = 1u;
                    st.renderStates[kD3DRENDERSTATE_AMBIENT] = 0xFF686868u;
                    st.material.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
                    st.material.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
                    st.lights[0].dltType = kD3DLIGHT_DIRECTIONAL;
                    st.lights[0].dcvDiffuse = {0.85f, 0.82f, 0.78f, 1.0f};
                    st.lights[0].dcvAmbient = {0.15f, 0.15f, 0.15f, 1.0f};
                    st.lights[0].dvDirection = {0.25f, 0.88f, -0.40f}; // travel into +Y/-Z -> Lsun faces -Y/+Z
                    st.lightSetMask = 1u;
                    st.lightEnabledMask = 1u;

                    NormalizedFfpVertex wall[4]{};
                    const float wx[4] = {0.0f, 0.0f, 6.4f, 6.4f};
                    const float wz[4] = {0.0f, 6.4f, 0.0f, 6.4f};
                    const float wu[4] = {0.0f, 0.0f, 1.0f, 1.0f};
                    const float wv[4] = {1.0f, 0.0f, 1.0f, 0.0f};
                    for (int k = 0; k < 4; ++k) {
                        wall[k].pos[0] = wx[k];
                        wall[k].pos[1] = 0.0f;
                        wall[k].pos[2] = wz[k];
                        wall[k].pos[3] = 1.0f;
                        wall[k].worldPos[0] = wx[k];
                        wall[k].worldPos[1] = 0.0f;
                        wall[k].worldPos[2] = wz[k];
                        wall[k].worldNormal[0] = 0.0f;
                        wall[k].worldNormal[1] = -1.0f;
                        wall[k].worldNormal[2] = 0.0f;
                        wall[k].diffuse[0] = wall[k].diffuse[1] = wall[k].diffuse[2] = wall[k].diffuse[3] = 1.0f;
                        wall[k].uv0[0] = wu[k];
                        wall[k].uv0[1] = wv[k];
                    }
                    const uint16_t idxs[6] = {0, 1, 2, 2, 1, 3};
                    const DWORD fvf = kD3DFVF_XYZ | kD3DFVF_NORMAL | kD3DFVF_TEX1;

                    auto renderWall = [&](const FfpState& curSt, const CsmTerrainConstants& curCsm, const ResolvedPbrMaterial& mat, std::vector<uint8_t>& outRgba) {
                        uint32_t rw = 0u, rh = 0u;
                        EXPECT(backend->DrawFfpPrimitives(
                            curSt, fvf, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
                            wall, 4u, idxs, 6u, rtv, nullptr, dummySrv, nullptr, 0u, &curCsm, -1.0f, &mat));
                        EXPECT(backend->ReadbackTexture2D(Dx7Surface::FromInterface(rtSurf)->GetGpuTexture(), 0u, outRgba, rw, rh));
                        EXPECT(rw == kRtW && rh == kRtH);
                    };

                    CsmTerrainConstants csmAngleA{};
                    csmAngleA.sunDirWorld[0] = 0.25f;
                    csmAngleA.sunDirWorld[1] = 0.88f;
                    csmAngleA.sunDirWorld[2] = -0.40f;
                    csmAngleA.cameraWorldPos[0] = 1.0f;
                    csmAngleA.cameraWorldPos[1] = -5.0f;
                    csmAngleA.cameraWorldPos[2] = 5.8f;

                    // (a) WindowParallax=0 produces identical pixels regardless of orm.a (0 vs 255).
                    std::vector<uint8_t> rbOffSplit, rbOffZero;
                    renderWall(st, csmAngleA, matOffSplit, rbOffSplit);
                    renderWall(st, csmAngleA, matOffZero, rbOffZero);
                    EXPECT(rbOffSplit == rbOffZero);

                    // (b) WindowParallax=1 with orm.a=0 leaves wall/frame half untouched.
                    std::vector<uint8_t> rbOnAngleA;
                    renderWall(st, csmAngleA, matOnSplit, rbOnAngleA);
                    uint32_t wallHalfMaxDiff = 0u;
                    for (uint32_t y = 2u; y < kRtH - 2u; ++y) {
                        for (uint32_t x = 2u; x < 28u; ++x) {
                            const size_t p = (static_cast<size_t>(y) * kRtW + x) * 4u;
                            for (size_t c = 0u; c < 3u; ++c) {
                                const uint32_t d = static_cast<uint32_t>(std::abs(
                                    static_cast<int>(rbOnAngleA[p + c]) - static_cast<int>(rbOffSplit[p + c])));
                                wallHalfMaxDiff = std::max(wallHalfMaxDiff, d);
                            }
                        }
                    }
                    EXPECT(wallHalfMaxDiff == 0u);

                    // Verify window half (x >= 36, orm.a=255) actually renders recessed interior instead of brick wall.
                    uint32_t winVsWallDiffSum = 0u;
                    for (uint32_t y = 4u; y < kRtH - 4u; ++y) {
                        for (uint32_t x = 36u; x < kRtW - 4u; ++x) {
                            const size_t p = (static_cast<size_t>(y) * kRtW + x) * 4u;
                            winVsWallDiffSum += static_cast<uint32_t>(std::abs(
                                static_cast<int>(rbOnAngleA[p + 0u]) - static_cast<int>(rbOffSplit[p + 0u])));
                        }
                    }
                    EXPECT(winVsWallDiffSum > 50000u);

                    // (c.1) WindowParallax=1 with orm.a=255 produces distinct parallax interior shift across two view angles.
                    CsmTerrainConstants csmAngleB = csmAngleA;
                    csmAngleB.cameraWorldPos[0] = 8.6f;
                    csmAngleB.cameraWorldPos[1] = -5.0f;
                    csmAngleB.cameraWorldPos[2] = 0.6f;

                    std::vector<uint8_t> rbOnAngleB;
                    renderWall(st, csmAngleB, matOnSplit, rbOnAngleB);

                    uint32_t parallaxDiffPixels = 0u;
                    uint32_t parallaxMaxDelta = 0u;
                    for (uint32_t y = 4u; y < kRtH - 4u; ++y) {
                        for (uint32_t x = 36u; x < kRtW - 4u; ++x) {
                            const size_t p = (static_cast<size_t>(y) * kRtW + x) * 4u;
                            uint32_t pxDelta = 0u;
                            for (size_t c = 0u; c < 3u; ++c) {
                                pxDelta = std::max(pxDelta, static_cast<uint32_t>(std::abs(
                                    static_cast<int>(rbOnAngleA[p + c]) - static_cast<int>(rbOnAngleB[p + c]))));
                            }
                            if (pxDelta >= 6u) {
                                ++parallaxDiffPixels;
                            }
                            parallaxMaxDelta = std::max(parallaxMaxDelta, pxDelta);
                        }
                    }
                    EXPECT(parallaxDiffPixels > 200u);
                    EXPECT(parallaxMaxDelta >= 12u);

                    // (c.2) Fresnel outer glass reflection under directional sun (mirror alignment vs sun behind wall).
                    FfpState stSpec = st;
                    stSpec.lights[0].dcvDiffuse = {1.0f, 1.0f, 1.0f, 1.0f};
                    stSpec.lights[0].dvDirection = {0.0f, 0.92f, -0.39f}; // Lsun = (0, -0.92, +0.39)

                    CsmTerrainConstants csmSunGlint{};
                    csmSunGlint.sunDirWorld[0] = 0.0f;
                    csmSunGlint.sunDirWorld[1] = 0.92f;
                    csmSunGlint.sunDirWorld[2] = -0.39f;
                    // For window point (4.8, 0, 3.2), V = normalize((0, -3.68, -1.56)) = (0, -0.92, -0.39) -> H = (0, -1, 0) = geomN!
                    csmSunGlint.cameraWorldPos[0] = 4.8f;
                    csmSunGlint.cameraWorldPos[1] = -3.68f;
                    csmSunGlint.cameraWorldPos[2] = 1.64f;

                    std::vector<uint8_t> rbSunGlint;
                    renderWall(stSpec, csmSunGlint, matOnSplit, rbSunGlint);

                    // Same camera, sun moved behind wall so direct sun specular is zero.
                    FfpState stNoSun = stSpec;
                    stNoSun.lights[0].dvDirection = {0.0f, -1.0f, 0.0f};
                    CsmTerrainConstants csmNoSun = csmSunGlint;
                    csmNoSun.sunDirWorld[0] = 0.0f;
                    csmNoSun.sunDirWorld[1] = -1.0f;
                    csmNoSun.sunDirWorld[2] = 0.0f;

                    std::vector<uint8_t> rbNoSun;
                    renderWall(stNoSun, csmNoSun, matOnSplit, rbNoSun);

                    // Sample center of window half (x=48, y=32 -> world (4.8, 0, 3.2)).
                    const size_t glintIdx = (32u * kRtW + 48u) * 4u;
                    const int glintLuma = static_cast<int>(rbSunGlint[glintIdx + 0u]) +
                                          static_cast<int>(rbSunGlint[glintIdx + 1u]) +
                                          static_cast<int>(rbSunGlint[glintIdx + 2u]);
                    const int noSunLuma = static_cast<int>(rbNoSun[glintIdx + 0u]) +
                                          static_cast<int>(rbNoSun[glintIdx + 1u]) +
                                          static_cast<int>(rbNoSun[glintIdx + 2u]);
                    EXPECT(glintLuma > noSunLuma + 120);

                    // (c.3) Fresnel outer glass reflection from a Stage 4 dynamic point light.
                    DynamicLightsConstants dynCb{};
                    dynCb.posRadius[0][0] = 4.8f;
                    dynCb.posRadius[0][1] = -3.68f;
                    dynCb.posRadius[0][2] = 4.76f; // L = (0, -0.92, +0.39) -> mirror reflection of V!
                    dynCb.posRadius[0][3] = 15.0f;
                    dynCb.dirConeCos[0][3] = -2.0f; // point light
                    dynCb.colorIntensity[0][0] = 0.15f;
                    dynCb.colorIntensity[0][1] = 0.55f;
                    dynCb.colorIntensity[0][2] = 1.00f;
                    dynCb.colorIntensity[0][3] = 3.0f;
                    dynCb.lightParams[0] = 1.0f;
                    dynCb.lightInfo[0] = 1u;
                    dynCb.lightInfo[1] = kDynLightFlagEnabled;
                    EXPECT(backend->UpdateDynamicLightsConstants(dynCb));

                    CsmTerrainConstants csmDynGlint = csmNoSun;
                    csmDynGlint.csmFlags[0] = kCsmFlagDynamicLightsEligible;

                    std::vector<uint8_t> rbDynGlint;
                    renderWall(stNoSun, csmDynGlint, matOnSplit, rbDynGlint);
                    EXPECT(static_cast<int>(rbDynGlint[glintIdx + 2u]) > static_cast<int>(rbNoSun[glintIdx + 2u]) + 35);

                    // (c.4) WindowNightGlow & Fog-of-War / Shroud isolation:
                    //   (1) Bright daytime FoW (material.diffuse = material.ambient = 0.25) must NOT trigger WindowNightGlow.
                    //   (2) Dim night scene activates WindowNightGlow in LoS and scales cleanly with FoW.
                    //   (3) Black shroud (material.diffuse = material.ambient = 0.0) leaks zero night glow or dynamic-light glass spec.
                    {
                        ResolvedPbrMaterial matGlowOn = matOnSplit;
                        matGlowOn.windowRoomSize = 1.0f; // 3x6 = 18 distinct cells across window half
                        matGlowOn.windowNightGlow = 1.5f;
                        ResolvedPbrMaterial matGlowOff = matGlowOn;
                        matGlowOff.windowNightGlow = 0.0f;

                        // (1) Daytime Fog of War: un-tinted scene lighting is bright midday, so night glow must be 0.0.
                        FfpState stDayFow = st;
                        stDayFow.material.diffuse = {0.25f, 0.25f, 0.25f, 1.0f};
                        stDayFow.material.ambient = {0.25f, 0.25f, 0.25f, 1.0f};

                        std::vector<uint8_t> rbDayFowGlowOn, rbDayFowGlowOff;
                        renderWall(stDayFow, csmAngleA, matGlowOn, rbDayFowGlowOn);
                        renderWall(stDayFow, csmAngleA, matGlowOff, rbDayFowGlowOff);
                        EXPECT(rbDayFowGlowOn == rbDayFowGlowOff);

                        // (2) Dim night scene: full LoS vs explored FoW (0.35).
                        FfpState stNightLos = st;
                        stNightLos.renderStates[kD3DRENDERSTATE_AMBIENT] = 0xFF141414u; // ~0.08
                        stNightLos.lights[0].dcvDiffuse = {0.10f, 0.10f, 0.12f, 1.0f};
                        stNightLos.lights[0].dcvAmbient = {0.02f, 0.02f, 0.03f, 1.0f};
                        stNightLos.lights[0].dvDirection = {0.0f, -1.0f, 0.0f};
                        stNightLos.material.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
                        stNightLos.material.ambient = {1.0f, 1.0f, 1.0f, 1.0f};

                        CsmTerrainConstants csmNight = csmNoSun;
                        csmNight.csmFlags[0] = 0u;

                        std::vector<uint8_t> rbNightLosOn, rbNightLosOff;
                        renderWall(stNightLos, csmNight, matGlowOn, rbNightLosOn);
                        renderWall(stNightLos, csmNight, matGlowOff, rbNightLosOff);

                        FfpState stNightFow = stNightLos;
                        stNightFow.material.diffuse = {0.35f, 0.35f, 0.35f, 1.0f};
                        stNightFow.material.ambient = {0.35f, 0.35f, 0.35f, 1.0f};

                        std::vector<uint8_t> rbNightFowOn, rbNightFowOff;
                        renderWall(stNightFow, csmNight, matGlowOn, rbNightFowOn);
                        renderWall(stNightFow, csmNight, matGlowOff, rbNightFowOff);

                        uint32_t losSumOn = 0u, losSumOff = 0u, losPeakDelta = 0u, losMaxR = 0u;
                        uint32_t fowSumOn = 0u, fowSumOff = 0u, fowMaxR = 0u;
                        for (uint32_t y = 4u; y < kRtH - 4u; ++y) {
                            for (uint32_t x = 36u; x < kRtW - 4u; ++x) {
                                const size_t p = (static_cast<size_t>(y) * kRtW + x) * 4u;
                                const uint32_t rLosOn = rbNightLosOn[p + 0u];
                                const uint32_t rLosOff = rbNightLosOff[p + 0u];
                                const uint32_t rFowOn = rbNightFowOn[p + 0u];
                                const uint32_t rFowOff = rbNightFowOff[p + 0u];
                                losSumOn += rLosOn;
                                losSumOff += rLosOff;
                                losMaxR = std::max(losMaxR, rLosOn);
                                if (rLosOn > rLosOff) {
                                    losPeakDelta = std::max(losPeakDelta, rLosOn - rLosOff);
                                }
                                fowSumOn += rFowOn;
                                fowSumOff += rFowOff;
                                fowMaxR = std::max(fowMaxR, rFowOn);
                            }
                        }
                        EXPECT(losPeakDelta >= 20u);
                        EXPECT(losSumOn > losSumOff + 2000u);
                        EXPECT(fowSumOn > fowSumOff + 200u);
                        EXPECT(fowMaxR * 2u < losMaxR); // FoW 0.35 scales night glow down cleanly vs LoS

                        // (3) Black shroud (0.0) with active night glow + dynamic point light + non-black fog color:
                        //     window half must remain completely black (zero glow/specular leak).
                        FfpState stShroud = stNightLos;
                        stShroud.renderStates[kD3DRENDERSTATE_FOGCOLOR] = 0xFF808080u;
                        stShroud.material.diffuse = {0.0f, 0.0f, 0.0f, 1.0f};
                        stShroud.material.ambient = {0.0f, 0.0f, 0.0f, 1.0f};

                        std::vector<uint8_t> rbShroud;
                        renderWall(stShroud, csmDynGlint, matGlowOn, rbShroud);
                        uint32_t shroudMaxChannel = 0u;
                        for (uint32_t y = 4u; y < kRtH - 4u; ++y) {
                            for (uint32_t x = 36u; x < kRtW - 4u; ++x) {
                                const size_t p = (static_cast<size_t>(y) * kRtW + x) * 4u;
                                shroudMaxChannel = std::max<uint32_t>(shroudMaxChannel, rbShroud[p + 0u]);
                                shroudMaxChannel = std::max<uint32_t>(shroudMaxChannel, rbShroud[p + 1u]);
                                shroudMaxChannel = std::max<uint32_t>(shroudMaxChannel, rbShroud[p + 2u]);
                            }
                        }
                        EXPECT(shroudMaxChannel == 0u);
                    }

                    // Reset dynamic lights CB cleanly.
                    DynamicLightsConstants zeroDyn{};
                    EXPECT(backend->UpdateDynamicLightsConstants(zeroDyn));
                }

                if (texOnSplit) texOnSplit->Release();
                if (texOffZero) texOffZero->Release();
                if (texOffSplit) texOffSplit->Release();
                if (rtSurf) rtSurf->Release();
            }

            dd7->Release();
        }

        std::filesystem::remove_all(tempDir, ec);
    }

    ResetBridgeState();
    EXPECT(Dx7Surface::GetLiveSurfaceCount() == baselineLive);
    EXPECT(D3D11Backend::GetLiveGpuResourceCount() == baselineGpu);
}

// ---------------------------------------------------------------------------
// S7-02: Clean-Room .glb Loader & Dx7MeshOverrideRegistry + _h_s2 Fall Math
// ---------------------------------------------------------------------------

std::vector<uint8_t> BuildSyntheticGlbForTest(
    const std::string& jsonText,
    const std::vector<uint8_t>& binData,
    bool includeBinChunk = true
) {
    std::string paddedJson = jsonText;
    while ((paddedJson.size() % 4u) != 0u) {
        paddedJson.push_back(' ');
    }

    std::vector<uint8_t> paddedBin = binData;
    while ((paddedBin.size() % 4u) != 0u) {
        paddedBin.push_back(0u);
    }

    const uint32_t jsonChunkLen = static_cast<uint32_t>(paddedJson.size());
    const uint32_t binChunkLen = static_cast<uint32_t>(paddedBin.size());
    uint32_t totalLen = 12u + 8u + jsonChunkLen;
    if (includeBinChunk) {
        totalLen += 8u + binChunkLen;
    }

    std::vector<uint8_t> out;
    out.reserve(totalLen);
    auto pushU32 = [&](uint32_t v) {
        out.push_back(static_cast<uint8_t>(v & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
    };

    pushU32(0x46546C67u); // "glTF"
    pushU32(2u);          // version 2
    pushU32(totalLen);

    pushU32(jsonChunkLen);
    pushU32(0x4E4F534Au); // "JSON"
    out.insert(out.end(), paddedJson.begin(), paddedJson.end());

    if (includeBinChunk) {
        pushU32(binChunkLen);
        pushU32(0x004E4942u); // "BIN\0"
        out.insert(out.end(), paddedBin.begin(), paddedBin.end());
    }
    return out;
}

template <typename T>
uint32_t AppendBytesAligned4(std::vector<uint8_t>& bin, const T* data, size_t count) {
    while ((bin.size() % 4u) != 0u) {
        bin.push_back(0u);
    }
    const uint32_t offset = static_cast<uint32_t>(bin.size());
    const auto* raw = reinterpret_cast<const uint8_t*>(data);
    bin.insert(bin.end(), raw, raw + count * sizeof(T));
    return offset;
}

void TransformRowVec3(const bw::dx7::D3DMATRIX& m, const float in[3], float out[3]) {
    out[0] = in[0] * m.m[0][0] + in[1] * m.m[1][0] + in[2] * m.m[2][0] + m.m[3][0];
    out[1] = in[0] * m.m[0][1] + in[1] * m.m[1][1] + in[2] * m.m[2][1] + m.m[3][1];
    out[2] = in[0] * m.m[0][2] + in[1] * m.m[1][2] + in[2] * m.m[2][2] + m.m[3][2];
}

void TestStage7GlbLoaderAndMeshOverrides() {
    using namespace bw::dx7;
    using namespace bw::dx7_bridge;

    // -----------------------------------------------------------------------
    // 1. Valid synthetic .glb: Single cube, GltfY vs SoaZ, AABB, file load
    // -----------------------------------------------------------------------
    {
        // Unit cube spanning X[-0.5, 0.5], Y[0.0, 2.0], Z[-0.5, 0.5] in glTF Y-up.
        const float pos[8][3] = {
            {-0.5f, 0.0f,  0.5f}, { 0.5f, 0.0f,  0.5f},
            { 0.5f, 2.0f,  0.5f}, {-0.5f, 2.0f,  0.5f},
            {-0.5f, 0.0f, -0.5f}, { 0.5f, 0.0f, -0.5f},
            { 0.5f, 2.0f, -0.5f}, {-0.5f, 2.0f, -0.5f},
        };
        const float norm[8][3] = {
            {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
            {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
            {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f},
            {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f},
        };
        const float uv[8][2] = {
            {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f},
            {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f},
        };
        const uint16_t idx[36] = {
            0,1,2, 0,2,3, 5,4,7, 5,7,6,
            4,0,3, 4,3,7, 1,5,6, 1,6,2,
            3,2,6, 3,6,7, 4,5,1, 4,1,0,
        };

        std::vector<uint8_t> bin;
        const uint32_t posOff = AppendBytesAligned4(bin, &pos[0][0], 24u);
        const uint32_t normOff = AppendBytesAligned4(bin, &norm[0][0], 24u);
        const uint32_t uvOff = AppendBytesAligned4(bin, &uv[0][0], 16u);
        const uint32_t idxOff = AppendBytesAligned4(bin, idx, 36u);

        std::ostringstream js;
        js << "{"
           << "\"asset\":{\"version\":\"2.0\"},"
           << "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
           << "\"nodes\":[{\"mesh\":0}],"
           << "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3}]}],"
           << "\"buffers\":[{\"byteLength\":" << bin.size() << "}],"
           << "\"bufferViews\":["
           << "{\"buffer\":0,\"byteOffset\":" << posOff << ",\"byteLength\":96},"
           << "{\"buffer\":0,\"byteOffset\":" << normOff << ",\"byteLength\":96},"
           << "{\"buffer\":0,\"byteOffset\":" << uvOff << ",\"byteLength\":64},"
           << "{\"buffer\":0,\"byteOffset\":" << idxOff << ",\"byteLength\":72}"
           << "],"
           << "\"accessors\":["
           << "{\"bufferView\":0,\"componentType\":5126,\"count\":8,\"type\":\"VEC3\"},"
           << "{\"bufferView\":1,\"componentType\":5126,\"count\":8,\"type\":\"VEC3\"},"
           << "{\"bufferView\":2,\"componentType\":5126,\"count\":8,\"type\":\"VEC2\"},"
           << "{\"bufferView\":3,\"componentType\":5123,\"count\":36,\"type\":\"SCALAR\"}"
           << "]}";

        const std::vector<uint8_t> glb = BuildSyntheticGlbForTest(js.str(), bin);

        GlbMeshData meshY{};
        std::string err;
        EXPECT(LoadGlbFromMemory(glb.data(), glb.size(), GlbUpAxis::GltfY, meshY, &err));
        EXPECT(err.empty());
        EXPECT(meshY.vertices.size() == 8u);
        EXPECT(meshY.indices.size() == 36u);
        EXPECT(meshY.submeshes.size() == 1u);
        EXPECT(meshY.submeshes[0].materialIndex == 0u);
        EXPECT(meshY.submeshes[0].baseVertex == 0u);
        EXPECT(meshY.submeshes[0].vertexCount == 8u);
        EXPECT(meshY.submeshes[0].indexOffset == 0u);
        EXPECT(meshY.submeshes[0].indexCount == 36u);
        // GltfY maps (x, y, z) -> (x, -z, y), so Y[0..2] -> Z[0..2] and Z[-0.5..0.5] -> Y[-0.5..0.5].
        EXPECT(std::fabs(meshY.minPos[0] - (-0.5f)) < 1e-5f);
        EXPECT(std::fabs(meshY.maxPos[0] - 0.5f) < 1e-5f);
        EXPECT(std::fabs(meshY.minPos[1] - (-0.5f)) < 1e-5f);
        EXPECT(std::fabs(meshY.maxPos[1] - 0.5f) < 1e-5f);
        EXPECT(std::fabs(meshY.minPos[2] - 0.0f) < 1e-5f);
        EXPECT(std::fabs(meshY.maxPos[2] - 2.0f) < 1e-5f);
        EXPECT(std::fabs(meshY.height - 2.0f) < 1e-5f);
        // Vertex 0: (-0.5, 0, 0.5) -> (-0.5, -0.5, 0.0); normal (0, 1, 0) -> (0, 0, 1).
        EXPECT(std::fabs(meshY.vertices[0].pos[1] - (-0.5f)) < 1e-5f);
        EXPECT(std::fabs(meshY.vertices[0].pos[2] - 0.0f) < 1e-5f);
        EXPECT(std::fabs(meshY.vertices[0].normal[2] - 1.0f) < 1e-5f);
        // Vertex 4 normal: (0, 0, 1) -> (0, -1, 0).
        EXPECT(std::fabs(meshY.vertices[4].normal[1] - (-1.0f)) < 1e-5f);

        // SoaZ keeps coordinates & normals unchanged.
        GlbMeshData meshZ{};
        EXPECT(LoadGlbFromMemory(glb.data(), glb.size(), GlbUpAxis::SoaZ, meshZ, &err));
        EXPECT(std::fabs(meshZ.vertices[2].pos[1] - 2.0f) < 1e-5f);
        EXPECT(std::fabs(meshZ.vertices[2].pos[2] - 0.5f) < 1e-5f);
        EXPECT(std::fabs(meshZ.vertices[0].normal[1] - 1.0f) < 1e-5f);
        EXPECT(std::fabs(meshZ.height - 1.0f) < 1e-5f);

        // LoadGlbFromFile round-trip on disk.
        const auto tempDir = MakeUniqueTempDir(L"s7_glb_file");
        const auto glbPath = tempDir / L"cube.glb";
        {
            std::ofstream ofs(glbPath, std::ios::binary);
            ofs.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        }
        GlbMeshData meshFromFile{};
        EXPECT(LoadGlbFromFile(glbPath.wstring(), GlbUpAxis::GltfY, meshFromFile, &err));
        EXPECT(meshFromFile.vertices.size() == meshY.vertices.size());
        EXPECT(meshFromFile.indices == meshY.indices);
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
    }

    // -----------------------------------------------------------------------
    // 2. Multi-material + embedded PNG image + COLOR_0 UBYTE/USHORT + TRS hierarchy
    // -----------------------------------------------------------------------
    {
        const float tri0Pos[3][3] = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
        const uint8_t tri0Idx[3] = {0u, 1u, 2u};
        const uint8_t tri0Col[3][4] = {
            {255u, 128u, 0u, 204u},
            {0u, 255u, 64u, 255u},
            {128u, 0u, 255u, 128u},
        };

        const float tri1Pos[3][3] = {{0.0f, 0.0f, 0.0f}, {0.0f, 2.0f, 0.0f}, {2.0f, 0.0f, 0.0f}};
        const uint32_t tri1Idx[3] = {0u, 1u, 2u};
        const uint16_t tri1Col[3][3] = {
            {65535u, 0u, 32768u},
            {0u, 65535u, 0u},
            {32768u, 32768u, 65535u},
        };

        const uint8_t fakePng[12] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au, 0xDEu, 0xADu, 0xBEu, 0xEFu};

        std::vector<uint8_t> bin;
        const uint32_t p0Off = AppendBytesAligned4(bin, &tri0Pos[0][0], 9u);
        const uint32_t i0Off = AppendBytesAligned4(bin, tri0Idx, 3u);
        const uint32_t c0Off = AppendBytesAligned4(bin, &tri0Col[0][0], 12u);
        const uint32_t p1Off = AppendBytesAligned4(bin, &tri1Pos[0][0], 9u);
        const uint32_t i1Off = AppendBytesAligned4(bin, tri1Idx, 3u);
        const uint32_t c1Off = AppendBytesAligned4(bin, &tri1Col[0][0], 9u);
        const uint32_t imgOff = AppendBytesAligned4(bin, fakePng, sizeof(fakePng));

        // Parent node: translate(1, 2, 3), rotate +90 deg around Y (q = [0, 0.70710678, 0, 0.70710678]), scale(2, 2, 2).
        // Child node: translate(0, 1, 0), mesh 0 (has 2 primitives: mat 0 and mat 1).
        std::ostringstream js;
        js << "{"
           << "\"asset\":{\"version\":\"2.0\"},"
           << "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
           << "\"nodes\":["
           << "{\"translation\":[1,2,3],\"rotation\":[0,0.70710678,0,0.70710678],\"scale\":[2,2,2],\"children\":[1]},"
           << "{\"translation\":[0,1,0],\"mesh\":0}"
           << "],"
           << "\"materials\":["
           << "{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0}}},"
           << "{\"name\":\"foliage\"}"
           << "],"
           << "\"textures\":[{\"source\":0}],"
           << "\"images\":[{\"bufferView\":6,\"mimeType\":\"image/png\"}],"
           << "\"meshes\":[{\"primitives\":["
           << "{\"material\":0,\"attributes\":{\"POSITION\":0,\"COLOR_0\":2},\"indices\":1},"
           << "{\"material\":1,\"attributes\":{\"POSITION\":3,\"COLOR_0\":5},\"indices\":4}"
           << "]}],"
           << "\"buffers\":[{\"byteLength\":" << bin.size() << "}],"
           << "\"bufferViews\":["
           << "{\"buffer\":0,\"byteOffset\":" << p0Off << ",\"byteLength\":36},"
           << "{\"buffer\":0,\"byteOffset\":" << i0Off << ",\"byteLength\":3},"
           << "{\"buffer\":0,\"byteOffset\":" << c0Off << ",\"byteLength\":12},"
           << "{\"buffer\":0,\"byteOffset\":" << p1Off << ",\"byteLength\":36},"
           << "{\"buffer\":0,\"byteOffset\":" << i1Off << ",\"byteLength\":12},"
           << "{\"buffer\":0,\"byteOffset\":" << c1Off << ",\"byteLength\":18},"
           << "{\"buffer\":0,\"byteOffset\":" << imgOff << ",\"byteLength\":12}"
           << "],"
           << "\"accessors\":["
           << "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
           << "{\"bufferView\":1,\"componentType\":5121,\"count\":3,\"type\":\"SCALAR\"},"
           << "{\"bufferView\":2,\"componentType\":5121,\"normalized\":true,\"count\":3,\"type\":\"VEC4\"},"
           << "{\"bufferView\":3,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
           << "{\"bufferView\":4,\"componentType\":5125,\"count\":3,\"type\":\"SCALAR\"},"
           << "{\"bufferView\":5,\"componentType\":5123,\"normalized\":true,\"count\":3,\"type\":\"VEC3\"}"
           << "]}";

        const std::vector<uint8_t> glb = BuildSyntheticGlbForTest(js.str(), bin);
        GlbMeshData mesh{};
        std::string err;
        EXPECT(LoadGlbFromMemory(glb.data(), glb.size(), GlbUpAxis::GltfY, mesh, &err));
        EXPECT(mesh.submeshes.size() == 2u);
        EXPECT(mesh.submeshes[0].materialIndex == 0u && mesh.submeshes[0].baseVertex == 0u && mesh.submeshes[0].vertexCount == 3u);
        EXPECT(mesh.submeshes[1].materialIndex == 1u && mesh.submeshes[1].baseVertex == 3u && mesh.submeshes[1].vertexCount == 3u);
        EXPECT(mesh.submeshes[0].indexOffset == 0u && mesh.submeshes[0].indexCount == 3u);
        EXPECT(mesh.submeshes[1].indexOffset == 3u && mesh.submeshes[1].indexCount == 3u);

        // Verify TRS baking for vertex 1 of prim 0:
        // local (1,0,0) -> child (1,1,0) -> scale(2) (2,2,0) -> rotY(+90deg) (0,2,-2) -> +t(1,2,3) = (1,4,1) glTF Y-up
        // -> GltfY (x, -z, y) = (1, -1, 4).
        const InstancedMeshVertex& v1 = mesh.vertices[mesh.submeshes[0].baseVertex + 1u];
        EXPECT(std::fabs(v1.pos[0] - 1.0f) < 1e-4f);
        EXPECT(std::fabs(v1.pos[1] - (-1.0f)) < 1e-4f);
        EXPECT(std::fabs(v1.pos[2] - 4.0f) < 1e-4f);

        // Verify UBYTE VEC4 COLOR_0 on submesh 0 vertex 0.
        const InstancedMeshVertex& v0 = mesh.vertices[mesh.submeshes[0].baseVertex + 0u];
        EXPECT(std::fabs(v0.color[0] - 1.0f) < 1e-3f);
        EXPECT(std::fabs(v0.color[1] - (128.0f / 255.0f)) < 1e-3f);
        EXPECT(std::fabs(v0.color[2] - 0.0f) < 1e-3f);
        EXPECT(std::fabs(v0.color[3] - (204.0f / 255.0f)) < 1e-3f);

        // Verify USHORT VEC3 COLOR_0 on submesh 1 vertex 0 (alpha defaults to 1.0).
        const InstancedMeshVertex& m1v0 = mesh.vertices[mesh.submeshes[1].baseVertex + 0u];
        EXPECT(std::fabs(m1v0.color[0] - 1.0f) < 1e-3f);
        EXPECT(std::fabs(m1v0.color[1] - 0.0f) < 1e-3f);
        EXPECT(std::fabs(m1v0.color[2] - (32768.0f / 65535.0f)) < 1e-3f);
        EXPECT(std::fabs(m1v0.color[3] - 1.0f) < 1e-5f);

        // Verify embedded PNG extraction and material baseColor mapping.
        EXPECT(mesh.embeddedImages.size() == 1u);
        EXPECT(mesh.embeddedImages[0].mimeType == "image/png");
        EXPECT(mesh.embeddedImages[0].bytes.size() == sizeof(fakePng));
        EXPECT(std::memcmp(mesh.embeddedImages[0].bytes.data(), fakePng, sizeof(fakePng)) == 0);
        EXPECT(mesh.materialBaseColorImageIndex[0] == 0);
        EXPECT(mesh.materialBaseColorImageIndex[1] == -1);
    }

    // -----------------------------------------------------------------------
    // 3. Automatic fallback normals & height-based wind/AO COLOR_0
    // -----------------------------------------------------------------------
    {
        // Vertical quad spanning Y[0..10] in glTF Y-up -> Z[0..10] in SoA Z-up.
        // Triangle winding CCW facing +Z in glTF -> faces -Y in SoA Z-up.
        const float pos[4][3] = {
            {0.0f,  0.0f, 0.0f},
            {2.0f,  0.0f, 0.0f},
            {2.0f,  5.0f, 0.0f},
            {0.0f, 10.0f, 0.0f},
        };
        const uint16_t idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};

        std::vector<uint8_t> bin;
        const uint32_t posOff = AppendBytesAligned4(bin, &pos[0][0], 12u);
        const uint32_t idxOff = AppendBytesAligned4(bin, idx, 6u);

        std::ostringstream js;
        js << "{"
           << "\"asset\":{\"version\":\"2.0\"},"
           << "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],"
           << "\"buffers\":[{\"byteLength\":" << bin.size() << "}],"
           << "\"bufferViews\":["
           << "{\"buffer\":0,\"byteOffset\":" << posOff << ",\"byteLength\":48},"
           << "{\"buffer\":0,\"byteOffset\":" << idxOff << ",\"byteLength\":12}"
           << "],"
           << "\"accessors\":["
           << "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
           << "{\"bufferView\":1,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}"
           << "]}";

        const std::vector<uint8_t> glb = BuildSyntheticGlbForTest(js.str(), bin);
        GlbMeshData mesh{};
        std::string err;
        EXPECT(LoadGlbFromMemory(glb.data(), glb.size(), GlbUpAxis::GltfY, mesh, &err));
        EXPECT(mesh.vertices.size() == 4u);
        EXPECT(std::fabs(mesh.height - 10.0f) < 1e-5f);

        // All 4 vertices lie on the same plane facing -Y in SoA space.
        for (const InstancedMeshVertex& v : mesh.vertices) {
            EXPECT(std::fabs(v.normal[0]) < 1e-4f);
            EXPECT(std::fabs(v.normal[1] - (-1.0f)) < 1e-4f);
            EXPECT(std::fabs(v.normal[2]) < 1e-4f);
            EXPECT(v.color[1] >= 0.0f && v.color[1] <= 1.0f);
            EXPECT(std::fabs(v.color[3] - 1.0f) < 1e-5f);
            EXPECT(std::fabs(v.color[0] - v.color[2]) < 1e-5f);
        }
        // Root (z=0): r=0, Mid (z=5): r=0.5^1.8, Top (z=10): r=1.0.
        EXPECT(std::fabs(mesh.vertices[0].color[0] - 0.0f) < 1e-5f);
        EXPECT(std::fabs(mesh.vertices[2].color[0] - std::pow(0.5f, 1.8f)) < 1e-4f);
        EXPECT(std::fabs(mesh.vertices[3].color[0] - 1.0f) < 1e-5f);
        EXPECT(mesh.vertices[0].color[1] != mesh.vertices[3].color[1]);
    }

    // -----------------------------------------------------------------------
    // 4. Malformed / truncated / OOB / cyclic .glb rejection tests
    // -----------------------------------------------------------------------
    {
        GlbMeshData mesh{};
        std::string err;

        // Null / tiny input.
        EXPECT(!LoadGlbFromMemory(nullptr, 0u, GlbUpAxis::GltfY, mesh, &err));
        const uint8_t tiny[8] = {0};
        EXPECT(!LoadGlbFromMemory(tiny, sizeof(tiny), GlbUpAxis::GltfY, mesh, &err));

        // Build a minimal valid triangle GLB to mutate for fault injection.
        const float pos[3][3] = {{0,0,0}, {1,0,0}, {0,1,0}};
        const uint16_t idx[3] = {0u, 1u, 2u};
        std::vector<uint8_t> bin;
        const uint32_t posOff = AppendBytesAligned4(bin, &pos[0][0], 9u);
        const uint32_t idxOff = AppendBytesAligned4(bin, idx, 3u);
        std::ostringstream baseJs;
        baseJs << "{\"asset\":{\"version\":\"2.0\"},"
               << "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],"
               << "\"buffers\":[{\"byteLength\":" << bin.size() << "}],"
               << "\"bufferViews\":["
               << "{\"buffer\":0,\"byteOffset\":" << posOff << ",\"byteLength\":36},"
               << "{\"buffer\":0,\"byteOffset\":" << idxOff << ",\"byteLength\":6}"
               << "],\"accessors\":["
               << "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
               << "{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}"
               << "]}";
        const std::vector<uint8_t> validGlb = BuildSyntheticGlbForTest(baseJs.str(), bin);
        EXPECT(LoadGlbFromMemory(validGlb.data(), validGlb.size(), GlbUpAxis::GltfY, mesh, &err));

        // Bad magic.
        {
            std::vector<uint8_t> bad = validGlb;
            bad[0] = 'X';
            EXPECT(!LoadGlbFromMemory(bad.data(), bad.size(), GlbUpAxis::GltfY, mesh, &err));
        }
        // Bad version.
        {
            std::vector<uint8_t> bad = validGlb;
            bad[4] = 1u;
            EXPECT(!LoadGlbFromMemory(bad.data(), bad.size(), GlbUpAxis::GltfY, mesh, &err));
        }
        // Truncated (header length != buffer size).
        {
            EXPECT(!LoadGlbFromMemory(validGlb.data(), validGlb.size() - 4u, GlbUpAxis::GltfY, mesh, &err));
        }
        // Excessive JSON nesting (> 32).
        {
            std::string deep;
            for (int i = 0; i < 40; ++i) deep += "{\"a\":";
            deep += "1";
            for (int i = 0; i < 40; ++i) deep += "}";
            const auto bad = BuildSyntheticGlbForTest(deep, {}, false);
            EXPECT(!LoadGlbFromMemory(bad.data(), bad.size(), GlbUpAxis::GltfY, mesh, &err));
        }
        // OOB bufferView (byteLength past BIN size).
        {
            std::ostringstream oobBv;
            oobBv << "{\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
                  << "\"buffers\":[{\"byteLength\":" << bin.size() << "}],"
                  << "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":9999}],"
                  << "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}]}";
            const auto bad = BuildSyntheticGlbForTest(oobBv.str(), bin);
            EXPECT(!LoadGlbFromMemory(bad.data(), bad.size(), GlbUpAxis::GltfY, mesh, &err));
        }
        // OOB accessor (count exceeds bufferView).
        {
            std::ostringstream oobAcc;
            oobAcc << "{\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
                   << "\"buffers\":[{\"byteLength\":" << bin.size() << "}],"
                   << "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
                   << "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":10,\"type\":\"VEC3\"}]}";
            const auto bad = BuildSyntheticGlbForTest(oobAcc.str(), bin);
            EXPECT(!LoadGlbFromMemory(bad.data(), bad.size(), GlbUpAxis::GltfY, mesh, &err));
        }
        // OOB triangle index (>= vertCount).
        {
            std::vector<uint8_t> badBin;
            const uint16_t badIdx[3] = {0u, 1u, 3u}; // vertCount is 3 -> index 3 is OOB!
            const uint32_t pOff = AppendBytesAligned4(badBin, &pos[0][0], 9u);
            const uint32_t iOff = AppendBytesAligned4(badBin, badIdx, 3u);
            std::ostringstream js;
            js << "{\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],"
               << "\"buffers\":[{\"byteLength\":" << badBin.size() << "}],"
               << "\"bufferViews\":["
               << "{\"buffer\":0,\"byteOffset\":" << pOff << ",\"byteLength\":36},"
               << "{\"buffer\":0,\"byteOffset\":" << iOff << ",\"byteLength\":6}"
               << "],\"accessors\":["
               << "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
               << "{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}"
               << "]}";
            const auto bad = BuildSyntheticGlbForTest(js.str(), badBin);
            EXPECT(!LoadGlbFromMemory(bad.data(), bad.size(), GlbUpAxis::GltfY, mesh, &err));
        }
        // Node graph cycle (0 -> 1 -> 0).
        {
            std::ostringstream cycJs;
            cycJs << "{\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
                  << "\"nodes\":[{\"children\":[1],\"mesh\":0},{\"children\":[0]}],"
                  << "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],"
                  << "\"buffers\":[{\"byteLength\":" << bin.size() << "}],"
                  << "\"bufferViews\":["
                  << "{\"buffer\":0,\"byteOffset\":" << posOff << ",\"byteLength\":36},"
                  << "{\"buffer\":0,\"byteOffset\":" << idxOff << ",\"byteLength\":6}"
                  << "],\"accessors\":["
                  << "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
                  << "{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}"
                  << "]}";
            const auto bad = BuildSyntheticGlbForTest(cycJs.str(), bin);
            EXPECT(!LoadGlbFromMemory(bad.data(), bad.size(), GlbUpAxis::GltfY, mesh, &err));
        }
    }

    // -----------------------------------------------------------------------
    // 5. overrides.ini parsing, traversal guard, clamping, priority matching & hot-reload
    // -----------------------------------------------------------------------
    {
        const std::string manifest =
            "\xEF\xBB\xBF"
            "; Stage 7 tree override manifest\n"
            "[override.birke1_ground]\n"
            "Model = Birke1\n"
            "Texture = textures/TreeGround.tga\n"
            "Biome = *\n"
            "Action = hide\n"
            "\n"
            "[override.birke1_default]\n"
            "Model = birke1\n"
            "Texture = birken.tga\n"
            "Biome = *\n"
            "Action = replace\n"
            "Mesh = models\\trees\\birke1.glb\n"
            "UpAxis = gltf_y\n"
            "BaseZMode = auto_min_z\n"
            "Scale = 1.15\n"
            "SwayAmplitude = 0.06\n"
            "LeafFlutter = 0.02\n"
            "BushBend = 0\n"
            "SnowAmount = 0.0\n"
            "Material0.Albedo = models/trees/birke_bark_alb.dds\n"
            "Material0.Normal = models/trees/birke_bark_nrm.dds\n"
            "Material0.Orm = models/trees/birke_bark_orm.dds\n"
            "Material0.NormalStrength = 1.4\n"
            "Material0.RoughScale = 0.9\n"
            "Material0.MetalScale = 0.0\n"
            "Material0.AoStrength = 1.2\n"
            "Material1.Albedo = models/trees/birke_leaf_alb.dds\n"
            "Material1.Foliage = 1\n"
            "Material1.AlphaCutout = 1\n"
            "Material1.SssStrength = 0.55\n"
            "\n"
            "[override.birke1_winter]\n"
            "Model = birke1\n"
            "Texture = birken.tga\n"
            "Biome = winter\n"
            "Action = replace\n"
            "Mesh = models/trees/birke1.glb\n"
            "SnowAmount = 0.85\n"
            "\n"
            "[override.birke1_fall]\n"
            "Model = birke1_h_s2\n"
            "Texture = birken.tga\n"
            "Action = replace\n"
            "Mesh = models/trees/birke1.glb\n"
            "UpAxis = soa_z\n"
            "BaseZMode = origin\n"
            "BaseZCm = -12.5\n"
            "FallFromVertices = 1\n"
            "BushBend = 1\n"
            "Scale = 999.0\n"          // clamped -> 10.0
            "SwayAmplitude = 5.0\n"    // clamped -> 0.50
            "LeafFlutter = -2.0\n"     // clamped -> 0.0
            "SnowAmount = 3.5\n"       // clamped -> 1.0
            "Material0.NormalStrength = 9.0\n" // clamped -> 3.0
            "Material0.RoughScale = 0.001\n"   // clamped -> 0.05
            "Material0.MetalScale = -1.0\n"    // clamped -> 0.0
            "Material0.AoStrength = 4.0\n"     // clamped -> 2.0
            "Material0.SssStrength = 8.0\n"    // clamped -> 2.0
            "\n"
            "[override.bad_traversal]\n"
            "Model = badtree1\n"
            "Action = replace\n"
            "Mesh = ../evil/escape.glb\n"
            "\n"
            "[override.bad_drive]\n"
            "Model = badtree2\n"
            "Action = replace\n"
            "Mesh = C:\\Windows\\evil.glb\n"
            "\n"
            "[override.bad_leading_slash]\n"
            "Model = badtree3\n"
            "Action = replace\n"
            "Mesh = /models/evil.glb\n"
            "\n"
            "[override.bad_ads]\n"
            "Model = badtree4\n"
            "Action = replace\n"
            "Mesh = models/tree.glb:stream\n";

        const std::vector<MeshOverrideSpec> specs = ParseMeshOverrideManifestText(manifest);
        EXPECT(specs.size() == 4u); // All 4 invalid path traversal entries rejected!

        const uint32_t birkeHash = HashModelTagAscii("birke1", 6u);
        const uint32_t birkeFallHash = HashModelTagAscii("birke1_h_s2", 11u);
        const uint32_t eicheHash = HashModelTagAscii("eiche1", 6u);

        // Exact Texture hide vs replace matching.
        const MeshOverrideSpec* mGround = MatchMeshOverrideSpec(specs, "treeground.tga", "temperate", birkeHash);
        EXPECT(mGround != nullptr);
        if (mGround) {
            EXPECT(mGround->id == "birke1_ground");
            EXPECT(mGround->action == MeshOverrideAction::Hide);
        }

        const MeshOverrideSpec* mTemp = MatchMeshOverrideSpec(specs, "birken.tga", "temperate", birkeHash);
        EXPECT(mTemp != nullptr);
        if (mTemp) {
            EXPECT(mTemp->id == "birke1_default");
            EXPECT(mTemp->action == MeshOverrideAction::Replace);
            EXPECT(mTemp->meshKey == "models/trees/birke1.glb");
            EXPECT(mTemp->upAxis == GlbUpAxis::GltfY);
            EXPECT(mTemp->baseZMode == MeshBaseZMode::AutoMinZ);
            EXPECT(std::fabs(mTemp->scale - 1.15f) < 1e-5f);
            EXPECT(mTemp->materials[0].albedoKey == "models/trees/birke_bark_alb.dds");
            EXPECT(mTemp->materials[0].normalKey == "models/trees/birke_bark_nrm.dds");
            EXPECT(mTemp->materials[0].ormKey == "models/trees/birke_bark_orm.dds");
            EXPECT(!mTemp->materials[0].foliage);
            EXPECT(mTemp->materials[1].foliage && mTemp->materials[1].alphaCutout);
            EXPECT(std::fabs(mTemp->materials[1].sssStrength - 0.55f) < 1e-5f);
        }

        // Exact Biome ("winter") beats wildcard Biome ("*").
        const MeshOverrideSpec* mWinter = MatchMeshOverrideSpec(specs, "BIRKEN.TGA", "winter", birkeHash);
        EXPECT(mWinter != nullptr);
        if (mWinter) {
            EXPECT(mWinter->id == "birke1_winter");
            EXPECT(std::fabs(mWinter->snowAmount - 0.85f) < 1e-5f);
        }

        // Clamping & fall spec verification.
        const MeshOverrideSpec* mFall = MatchMeshOverrideSpec(specs, "birken.tga", "temperate", birkeFallHash);
        EXPECT(mFall != nullptr);
        if (mFall) {
            EXPECT(mFall->upAxis == GlbUpAxis::SoaZ);
            EXPECT(mFall->baseZMode == MeshBaseZMode::Origin);
            EXPECT(std::fabs(mFall->baseZCm - (-12.5f)) < 1e-5f);
            EXPECT(mFall->fallFromVertices && mFall->bushBend);
            EXPECT(std::fabs(mFall->scale - 10.0f) < 1e-5f);
            EXPECT(std::fabs(mFall->swayAmplitude - 0.50f) < 1e-5f);
            EXPECT(std::fabs(mFall->leafFlutter - 0.0f) < 1e-5f);
            EXPECT(std::fabs(mFall->snowAmount - 1.0f) < 1e-5f);
            EXPECT(std::fabs(mFall->materials[0].normalStrength - 3.0f) < 1e-5f);
            EXPECT(std::fabs(mFall->materials[0].roughScale - 0.05f) < 1e-5f);
            EXPECT(std::fabs(mFall->materials[0].metalScale - 0.0f) < 1e-5f);
            EXPECT(std::fabs(mFall->materials[0].aoStrength - 2.0f) < 1e-5f);
            EXPECT(std::fabs(mFall->materials[0].sssStrength - 2.0f) < 1e-5f);
        }

        // Non-matching model hash returns nullptr.
        EXPECT(MatchMeshOverrideSpec(specs, "birken.tga", "temperate", eicheHash) == nullptr);

        // Hot-reload registry test on disk.
        const auto tempDir = MakeUniqueTempDir(L"s7_mesh_override_reg");
        const auto modelsDir = tempDir / L"bw_assets" / L"models";
        const auto iniPath = modelsDir / L"overrides.ini";
        std::error_code ec;
        std::filesystem::create_directories(modelsDir, ec);

        Dx7MeshOverrideRegistry reg;
        EXPECT(!reg.HasAnyOverridesAt(tempDir.wstring(), 1000u));

        {
            std::ofstream ofs(iniPath, std::ios::binary);
            ofs << manifest;
        }
        // Within 500 ms throttle -> still cached empty.
        EXPECT(!reg.HasAnyOverridesAt(tempDir.wstring(), 1200u));
        // After 500 ms -> hot-reloads manifest!
        EXPECT(reg.HasAnyOverridesAt(tempDir.wstring(), 1600u));
        EXPECT(reg.GetOverrideCount() == 4u);

        MeshOverrideSpec lookedUp{};
        EXPECT(reg.LookupAt(tempDir.wstring(), birkeHash, "treeground.tga", "temperate", 1650u, lookedUp));
        EXPECT(lookedUp.action == MeshOverrideAction::Hide);
        EXPECT(reg.LookupAt(tempDir.wstring(), birkeHash, "birken.tga", "winter", 1650u, lookedUp));
        EXPECT(lookedUp.id == "birke1_winter");
        EXPECT(!reg.LookupAt(tempDir.wstring(), eicheHash, "birken.tga", "temperate", 1650u, lookedUp));

        // Removing overrides.ini clears registry after throttle interval.
        std::filesystem::remove(iniPath, ec);
        EXPECT(!reg.HasAnyOverridesAt(tempDir.wstring(), 2200u));
        EXPECT(reg.GetOverrideCount() == 0u);
        reg.Reset();

        std::filesystem::remove_all(tempDir, ec);
    }

    // -----------------------------------------------------------------------
    // 6. ComputeMinVertexZ & ComputeOverrideLocalToDiff3dMatrix alignment math
    // -----------------------------------------------------------------------
    {
        NormalizedFfpVertex recVerts[3]{};
        recVerts[0].pos[2] = 483.5f;
        recVerts[1].pos[2] = -483.5f;
        recVerts[2].pos[2] = 120.0f;
        const float minZ = ComputeMinVertexZ(recVerts, 3u, 0.0f);
        EXPECT(std::fabs(minZ - (-483.5f)) < 1e-4f);

        const bw::dx7::D3DMATRIX localToDiff3d = ComputeOverrideLocalToDiff3dMatrix(minZ, 1.0f, nullptr);
        const float rootGlb[3] = {0.0f, 0.0f, 0.0f};
        const float topGlb[3] = {0.0f, 0.0f, 9.67f};
        float rootDiff[3]{};
        float topDiff[3]{};
        TransformRowVec3(localToDiff3d, rootGlb, rootDiff);
        TransformRowVec3(localToDiff3d, topGlb, topDiff);
        EXPECT(std::fabs(rootDiff[0]) < 1e-4f && std::fabs(rootDiff[1]) < 1e-4f && std::fabs(rootDiff[2] - (-483.5f)) < 1e-3f);
        EXPECT(std::fabs(topDiff[0]) < 1e-4f && std::fabs(topDiff[1]) < 1e-4f && std::fabs(topDiff[2] - 483.5f) < 1e-3f);

        // Retail world matrix: 0.01 cm->m scale + +4.855 m Z translation.
        bw::dx7::D3DMATRIX world = MakeIdentityD3DMatrix();
        world.m[0][0] = 0.01f;
        world.m[1][1] = 0.01f;
        world.m[2][2] = 0.01f;
        world.m[3][2] = 4.855f;

        const bw::dx7::D3DMATRIX fullWorld = MultiplyD3DMatrix(localToDiff3d, world);
        float rootWorld[3]{};
        float topWorld[3]{};
        TransformRowVec3(fullWorld, rootGlb, rootWorld);
        TransformRowVec3(fullWorld, topGlb, topWorld);
        EXPECT(std::fabs(rootWorld[2] - 0.02f) < 1e-4f);
        EXPECT(std::fabs(topWorld[2] - 9.69f) < 1e-4f);
    }

    // -----------------------------------------------------------------------
    // 7. ComputeFallRotationFromVertices: upright vs 85-deg topple vs 180-deg flip
    // -----------------------------------------------------------------------
    {
        // (a) Upright tree (within 2 deg) -> exact identity.
        NormalizedFfpVertex upright[4]{};
        upright[0].pos[0] = 0.0f; upright[0].pos[1] = 0.0f; upright[0].pos[2] = 0.0f;
        upright[1].pos[0] = 1.0f; upright[1].pos[1] = 0.0f; upright[1].pos[2] = 500.0f;
        upright[2].pos[0] = 5.0f; upright[2].pos[1] = 2.0f; upright[2].pos[2] = 900.0f;
        upright[3].pos[0] = -3.0f; upright[3].pos[1] = 1.0f; upright[3].pos[2] = 950.0f;

        bw::dx7::D3DMATRIX rotUpright{};
        EXPECT(ComputeFallRotationFromVertices(upright, 4u, 0.0f, rotUpright));
        const bw::dx7::D3DMATRIX id = MakeIdentityD3DMatrix();
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                EXPECT(std::fabs(rotUpright.m[r][c] - id.m[r][c]) < 1e-6f);
            }
        }

        // (b) 85-deg toppled tree along +Y.
        constexpr float kPi = 3.14159265358979323846f;
        const float tiltRad = 85.0f * (kPi / 180.0f);
        const float sin85 = std::sin(tiltRad);
        const float cos85 = std::cos(tiltRad);

        NormalizedFfpVertex toppled[5]{};
        const float heights[5] = {0.0f, 200.0f, 600.0f, 800.0f, 1000.0f};
        for (int i = 0; i < 5; ++i) {
            toppled[i].pos[0] = 0.0f;
            toppled[i].pos[1] = heights[i] * sin85;
            toppled[i].pos[2] = heights[i] * cos85;
        }

        bw::dx7::D3DMATRIX rotFall{};
        EXPECT(ComputeFallRotationFromVertices(toppled, 5u, 0.0f, rotFall));

        // Verify orthonormality (R * R^T == I).
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                const float dot = rotFall.m[r][0] * rotFall.m[c][0] +
                                  rotFall.m[r][1] * rotFall.m[c][1] +
                                  rotFall.m[r][2] * rotFall.m[c][2];
                EXPECT(std::fabs(dot - ((r == c) ? 1.0f : 0.0f)) < 1e-4f);
            }
        }

        // Verify (0, 0, 1) * rotFall matches ~85 deg toward +Y within 2 deg.
        const float upVec[3] = {0.0f, 0.0f, 1.0f};
        float tiltedUp[3]{};
        TransformRowVec3(rotFall, upVec, tiltedUp);
        const float cosAngleErr = tiltedUp[0] * 0.0f + tiltedUp[1] * sin85 + tiltedUp[2] * cos85;
        const float angleErrDeg = std::acos(std::clamp(cosAngleErr, -1.0f, 1.0f)) * (180.0f / kPi);
        EXPECT(angleErrDeg < 2.0f);
        EXPECT(std::fabs(tiltedUp[1] - sin85) < 1e-4f);
        EXPECT(std::fabs(tiltedUp[2] - cos85) < 1e-4f);

        // Verify combined local-to-diff3d keeps trunk base pinned and tilts crown.
        const bw::dx7::D3DMATRIX fallLocal = ComputeOverrideLocalToDiff3dMatrix(0.0f, 1.0f, &rotFall);
        const float baseM[3] = {0.0f, 0.0f, 0.0f};
        const float crownM[3] = {0.0f, 0.0f, 10.0f};
        float baseOut[3]{}, crownOut[3]{};
        TransformRowVec3(fallLocal, baseM, baseOut);
        TransformRowVec3(fallLocal, crownM, crownOut);
        EXPECT(std::fabs(baseOut[0]) < 1e-4f && std::fabs(baseOut[1]) < 1e-4f && std::fabs(baseOut[2]) < 1e-4f);
        EXPECT(std::fabs(crownOut[1] - 1000.0f * sin85) < 1e-2f);
        EXPECT(std::fabs(crownOut[2] - 1000.0f * cos85) < 1e-2f);

        // (c) 180-degree inverted vertices -> safe orthonormal flip, no NaNs.
        NormalizedFfpVertex inverted[2]{};
        inverted[0].pos[2] = 0.0f;
        inverted[1].pos[2] = -500.0f;
        bw::dx7::D3DMATRIX rotFlip{};
        EXPECT(ComputeFallRotationFromVertices(inverted, 2u, 0.0f, rotFlip));
        float flippedUp[3]{};
        TransformRowVec3(rotFlip, upVec, flippedUp);
        EXPECT(std::fabs(flippedUp[0]) < 1e-5f);
        EXPECT(std::fabs(flippedUp[1]) < 1e-5f);
        EXPECT(std::fabs(flippedUp[2] - (-1.0f)) < 1e-5f);

        // (d) Degenerate / null input -> returns false and outputs identity.
        bw::dx7::D3DMATRIX rotDegen{};
        EXPECT(!ComputeFallRotationFromVertices(nullptr, 0u, 0.0f, rotDegen));
        EXPECT(std::fabs(rotDegen.m[2][2] - 1.0f) < 1e-6f);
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
    TestPixelFormatsAndColorKey();
    TestSurfaceBlt();
    TestSurfaceLifecycleAndMetadata();
    TestMipmapsFlipAndZBuffer();
    TestLegacySurfaceAndBinkCompat();
    TestSurfaceGdiDc();
    TestMultithreadedLoadThreadStress();
    TestD3D11WarpInitShadersAndTeardown();
    TestD3D11WarpLazyMipmapColorKeyRtvDsvUpload();
    TestD3D11WarpSwapChainPresentResizeAndRecovery();
    TestD3D11WarpConcurrentLoadThreadSafeSync();
    TestD3D7ConstantsAndFollowups();
    TestDirect3D7Core();
    TestVertexBufferAndProcessVertices();
    TestD3D11WarpGpuAuthoritativeCoherence();
    TestFfpStateDefaultsAndStateBlocks();
    TestFvfNormalizationAll11Observed();
    TestD3D11StateCacheAndSamplerDescriptors();
    TestD3D11WarpFfpShadersRingsAndRendering();
    TestD3D7DeviceCoreClearAndEnumTextureFormats();
    TestD3D7DeviceWarpEndToEndRendering();
    TestBridgeStateAndSlice2Followups();
    TestCsmCascadeMathAndTexelSnapping();
    TestD3D11WarpCsmRecorderAndShadowPass();
    TestD3D11WarpTerrainMicroDetailAndFollowupF4();
    TestRetailSoaAbiBitChecksRenderThreadAndStateBlockRaii();
    TestS211AuditLightingCsmCastersAndNyquistDetail();
    TestS212ConcurrentLoadThreadRttSelfTest();
    TestS215ParticleDoubleUnlockAndCrossThreadVbContention();
    TestS215Rgb24AndGenericBitmaskSurfaces();
    TestWindowsSdkDx7AbiCrossCheck();
    TestStage4AdaptiveFogMaxFpsAndBridge();
    TestStage4WorldRecorderAndDynamicLightsWarp();
    TestStage4SsaoFxaaAndDepthSrvWarp();
    TestStage4SsaoFlatSlopeNoHorizontalStripes();
    TestStage4LootOverlayProjectionAndWarp();
    TestStage4ForcedDepthSrvFailureWarp();
    TestStage4FullIntegrationWarp();
#ifdef BW_ENABLE_CAPTURE_AB
    TestCaptureConfigIniParsingAndClamping();
    TestCaptureWicPngRoundTrip();
    TestCaptureDualPassWorldEndAndStatusDotWarp();
    TestCaptureVideoDimensionsAndFfmpegCommandLine();
    TestCapturePairedFrameQueueBackpressure();
    TestCaptureF10MenuNonCarryoverAndMissionF11GatingWarp();
    TestCaptureDownsampleAndAsyncStagingRingWarp();
#endif
    TestPauseBannerAndTacticalOverlayWarp();
    TestStage5GpuGrassHelpersAndWarp();
    TestStage55AssetLoaderAndWarp();
    TestStage6PbrMaterialsAndWarp();
    TestStage56BridgeBlastOpsAndCallbacks();
    TestStage56BlastMaskCpuAndPersistence();
    TestStage56BlastCutoutAndScorchWarp();
    TestStage7WindowParallaxManifestAndWarp();
    TestStage7GlbLoaderAndMeshOverrides();

    if (g_failures != 0) {
        std::fprintf(stderr, "bw_dx7_tests FAILED with %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("bw_dx7_tests PASSED\n");
    return 0;
}
