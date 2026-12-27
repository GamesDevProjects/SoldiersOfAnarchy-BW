#include "dx7/dx7_d3d.h"

#include "common/bw_logger.h"
#include "dx7/dx7_ddraw.h"
#include "dx7/dx7_formats.h"
#include "dx7/dx7_guids.h"
#include "dx7/dx7_surface.h"
#include "dx7/dx7_vb.h"

#include <atomic>
#include <cstring>

namespace bw::dx7 {

namespace {

std::atomic<Dx7Direct3D::DeviceFactoryFn> g_deviceFactory{nullptr};

bool IsSupportedDeviceGuid(REFCLSID riid) noexcept {
    return GuidEquals(riid, kIID_IDirect3DTnLHalDevice) ||
           GuidEquals(riid, kIID_IDirect3DHALDevice) ||
           GuidEquals(riid, kIID_IDirect3DRGBDevice);
}

void FillPrimCaps(D3DPRIMCAPS& caps) noexcept {
    std::memset(&caps, 0, sizeof(D3DPRIMCAPS));
    caps.dwSize = sizeof(D3DPRIMCAPS);
    caps.dwMiscCaps =
        kD3DPMISCCAPS_MASKZ |
        kD3DPMISCCAPS_CULLNONE |
        kD3DPMISCCAPS_CULLCW |
        kD3DPMISCCAPS_CULLCCW;
    caps.dwRasterCaps =
        kD3DPRASTERCAPS_DITHER |
        kD3DPRASTERCAPS_ZTEST |
        kD3DPRASTERCAPS_FOGVERTEX |
        kD3DPRASTERCAPS_FOGTABLE |
        kD3DPRASTERCAPS_MIPMAPLODBIAS |
        kD3DPRASTERCAPS_ZBIAS |
        kD3DPRASTERCAPS_ANISOTROPY |
        kD3DPRASTERCAPS_WFOG |
        kD3DPRASTERCAPS_ZFOG;
    caps.dwZCmpCaps =
        kD3DPCMPCAPS_NEVER |
        kD3DPCMPCAPS_LESS |
        kD3DPCMPCAPS_EQUAL |
        kD3DPCMPCAPS_LESSEQUAL |
        kD3DPCMPCAPS_GREATER |
        kD3DPCMPCAPS_NOTEQUAL |
        kD3DPCMPCAPS_GREATEREQUAL |
        kD3DPCMPCAPS_ALWAYS;
    caps.dwSrcBlendCaps =
        kD3DPBLENDCAPS_ZERO |
        kD3DPBLENDCAPS_ONE |
        kD3DPBLENDCAPS_SRCCOLOR |
        kD3DPBLENDCAPS_INVSRCCOLOR |
        kD3DPBLENDCAPS_SRCALPHA |
        kD3DPBLENDCAPS_INVSRCALPHA |
        kD3DPBLENDCAPS_DESTALPHA |
        kD3DPBLENDCAPS_INVDESTALPHA |
        kD3DPBLENDCAPS_DESTCOLOR |
        kD3DPBLENDCAPS_INVDESTCOLOR |
        kD3DPBLENDCAPS_SRCALPHASAT |
        kD3DPBLENDCAPS_BOTHSRCALPHA |
        kD3DPBLENDCAPS_BOTHINVSRCALPHA;
    caps.dwDestBlendCaps = caps.dwSrcBlendCaps;
    caps.dwAlphaCmpCaps = caps.dwZCmpCaps;
    caps.dwShadeCaps =
        kD3DPSHADECAPS_COLORFLATRGB |
        kD3DPSHADECAPS_COLORGOURAUDRGB |
        kD3DPSHADECAPS_SPECULARFLATRGB |
        kD3DPSHADECAPS_SPECULARGOURAUDRGB |
        kD3DPSHADECAPS_ALPHAFLATBLEND |
        kD3DPSHADECAPS_ALPHAGOURAUDBLEND |
        kD3DPSHADECAPS_FOGFLAT |
        kD3DPSHADECAPS_FOGGOURAUD;
    caps.dwTextureCaps =
        kD3DPTEXTURECAPS_PERSPECTIVE |
        kD3DPTEXTURECAPS_ALPHA |
        kD3DPTEXTURECAPS_TRANSPARENCY |
        kD3DPTEXTURECAPS_BORDER |
        kD3DPTEXTURECAPS_TEXREPEATNOTSCALEDBYSIZE |
        kD3DPTEXTURECAPS_NONPOW2CONDITIONAL |
        kD3DPTEXTURECAPS_PROJECTED |
        kD3DPTEXTURECAPS_COLORKEYBLEND;
    caps.dwTextureFilterCaps =
        kD3DPTFILTERCAPS_NEAREST |
        kD3DPTFILTERCAPS_LINEAR |
        kD3DPTFILTERCAPS_MIPNEAREST |
        kD3DPTFILTERCAPS_MIPLINEAR |
        kD3DPTFILTERCAPS_LINEARMIPNEAREST |
        kD3DPTFILTERCAPS_LINEARMIPLINEAR |
        kD3DPTFILTERCAPS_MINFPOINT |
        kD3DPTFILTERCAPS_MINFLINEAR |
        kD3DPTFILTERCAPS_MINFANISOTROPIC |
        kD3DPTFILTERCAPS_MIPFPOINT |
        kD3DPTFILTERCAPS_MIPFLINEAR |
        kD3DPTFILTERCAPS_MAGFPOINT |
        kD3DPTFILTERCAPS_MAGFLINEAR |
        kD3DPTFILTERCAPS_MAGFANISOTROPIC;
    caps.dwTextureBlendCaps =
        kD3DPTBLENDCAPS_DECAL |
        kD3DPTBLENDCAPS_MODULATE |
        kD3DPTBLENDCAPS_DECALALPHA |
        kD3DPTBLENDCAPS_MODULATEALPHA |
        kD3DPTBLENDCAPS_COPY |
        kD3DPTBLENDCAPS_ADD;
    caps.dwTextureAddressCaps =
        kD3DPTADDRESSCAPS_WRAP |
        kD3DPTADDRESSCAPS_MIRROR |
        kD3DPTADDRESSCAPS_CLAMP |
        kD3DPTADDRESSCAPS_BORDER |
        kD3DPTADDRESSCAPS_INDEPENDENTUV;
    caps.dwStippleWidth = 0u;
    caps.dwStippleHeight = 0u;
}

} // namespace

void FillTnLHalDeviceDesc(D3DDEVICEDESC7& desc) noexcept {
    std::memset(&desc, 0, sizeof(D3DDEVICEDESC7));

    desc.dwDevCaps =
        kD3DDEVCAPS_FLOATTLVERTEX |
        kD3DDEVCAPS_EXECUTESYSTEMMEMORY |
        kD3DDEVCAPS_EXECUTEVIDEOMEMORY |
        kD3DDEVCAPS_TLVERTEXSYSTEMMEMORY |
        kD3DDEVCAPS_TLVERTEXVIDEOMEMORY |
        kD3DDEVCAPS_TEXTURESYSTEMMEMORY |
        kD3DDEVCAPS_TEXTUREVIDEOMEMORY |
        kD3DDEVCAPS_DRAWPRIMTLVERTEX |
        kD3DDEVCAPS_CANRENDERAFTERFLIP |
        kD3DDEVCAPS_TEXTURENONLOCALVIDMEM |
        kD3DDEVCAPS_DRAWPRIMITIVES2 |
        kD3DDEVCAPS_DRAWPRIMITIVES2EX |
        kD3DDEVCAPS_CANBLTSYSTONONLOCAL |
        kD3DDEVCAPS_HWRASTERIZATION |
        kD3DDEVCAPS_HWTRANSFORMANDLIGHT;

    FillPrimCaps(desc.dpcLineCaps);
    FillPrimCaps(desc.dpcTriCaps);

    desc.dwDeviceRenderBitDepth = kDDBD_16 | kDDBD_32;
    desc.dwDeviceZBufferBitDepth = kDDBD_16 | kDDBD_24 | kDDBD_32;
    desc.dwMinTextureWidth = 1u;
    desc.dwMinTextureHeight = 1u;
    desc.dwMaxTextureWidth = 4096u;
    desc.dwMaxTextureHeight = 4096u;
    desc.dwMaxTextureRepeat = 8192u;
    desc.dwMaxTextureAspectRatio = 4096u;
    desc.dwMaxAnisotropy = 16u;
    desc.dvGuardBandLeft = -32768.0f;
    desc.dvGuardBandTop = -32768.0f;
    desc.dvGuardBandRight = 32768.0f;
    desc.dvGuardBandBottom = 32768.0f;
    desc.dvExtentsAdjust = 0.0f;
    desc.dwStencilCaps = 0u;
    desc.dwFVFCaps = (8u & kD3DFVFCAPS_TEXCOORDCOUNTMASK) | kD3DFVFCAPS_DONOTSTRIPELEMENTS;
    desc.dwTextureOpCaps =
        kD3DTEXOPCAPS_DISABLE |
        kD3DTEXOPCAPS_SELECTARG1 |
        kD3DTEXOPCAPS_SELECTARG2 |
        kD3DTEXOPCAPS_MODULATE |
        kD3DTEXOPCAPS_MODULATE2X |
        kD3DTEXOPCAPS_MODULATE4X |
        kD3DTEXOPCAPS_ADD |
        kD3DTEXOPCAPS_ADDSIGNED |
        kD3DTEXOPCAPS_ADDSIGNED2X |
        kD3DTEXOPCAPS_SUBTRACT |
        kD3DTEXOPCAPS_ADDSMOOTH |
        kD3DTEXOPCAPS_BLENDDIFFUSEALPHA |
        kD3DTEXOPCAPS_BLENDTEXTUREALPHA |
        kD3DTEXOPCAPS_BLENDFACTORALPHA |
        kD3DTEXOPCAPS_BLENDTEXTUREALPHAPM |
        kD3DTEXOPCAPS_BLENDCURRENTALPHA;
    desc.wMaxTextureBlendStages = 2u;
    desc.wMaxSimultaneousTextures = 2u;
    desc.dwMaxActiveLights = 8u;
    desc.dvMaxVertexW = 1.0e10f;
    desc.deviceGUID = kIID_IDirect3DTnLHalDevice;
    desc.wMaxUserClipPlanes = 6u;
    desc.wMaxVertexBlendMatrices = 1u;
    desc.dwVertexProcessingCaps =
        kD3DVTXPCAPS_TEXGEN |
        kD3DVTXPCAPS_MATERIALSOURCE7 |
        kD3DVTXPCAPS_DIRECTIONALLIGHTS |
        kD3DVTXPCAPS_POSITIONALLIGHTS |
        kD3DVTXPCAPS_LOCALVIEWER;
}

Dx7Direct3D::Dx7Direct3D(Dx7DirectDraw* owner) noexcept
    : owner_(owner) {}

void Dx7Direct3D::SetDeviceFactory(DeviceFactoryFn factory) noexcept {
    g_deviceFactory.store(factory, std::memory_order_release);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3D::QueryInterface(REFIID riid, void** ppvObject) {
    return owner_->QueryInterface(riid, ppvObject);
}

ULONG STDMETHODCALLTYPE Dx7Direct3D::AddRef() {
    return owner_->AddRef();
}

ULONG STDMETHODCALLTYPE Dx7Direct3D::Release() {
    return owner_->Release();
}

HRESULT STDMETHODCALLTYPE Dx7Direct3D::EnumDevices(
    LPD3DENUMDEVICESCALLBACK7 lpEnumDevicesCallback,
    LPVOID lpUserArg
) {
    if (!lpEnumDevicesCallback) {
        return kDDERR_INVALIDPARAMS;
    }

    D3DDEVICEDESC7 desc{};
    FillTnLHalDeviceDesc(desc);

    char deviceDescription[] = "Direct3D T&L HAL (Basov Works D3D11)";
    char deviceName[] = "Direct3D T&L HAL";

    BW_LOG_INFO("IDirect3D7::EnumDevices -> IID_IDirect3DTnLHalDevice");
    lpEnumDevicesCallback(deviceDescription, deviceName, &desc, lpUserArg);
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3D::CreateDevice(
    REFCLSID rclsid,
    IDirectDrawSurface7* lpDDS,
    IDirect3DDevice7** lplpD3DDevice
) {
    if (!lplpD3DDevice) {
        return kDDERR_INVALIDPARAMS;
    }
    *lplpD3DDevice = nullptr;

    if (!lpDDS) {
        return kDDERR_INVALIDPARAMS;
    }
    if (!IsSupportedDeviceGuid(rclsid)) {
        return kD3DERR_INVALID_DEVICE;
    }

    Dx7Surface* targetSurface = Dx7Surface::FromInterface(lpDDS);
    if (!targetSurface) {
        return kDDERR_INVALIDPARAMS;
    }

    const DeviceFactoryFn factory = g_deviceFactory.load(std::memory_order_acquire);
    if (factory != nullptr) {
        return factory(owner_, this, rclsid, targetSurface, lplpD3DDevice);
    }

    BW_LOG_INFO("IDirect3D7::CreateDevice stub invoked (device implementation pending s2-6)");
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3D::CreateVertexBuffer(
    D3DVERTEXBUFFERDESC* lpVBDesc,
    IDirect3DVertexBuffer7** lplpD3DVertexBuffer,
    DWORD /*dwFlags*/
) {
    if (!lpVBDesc || !lplpD3DVertexBuffer) {
        if (lplpD3DVertexBuffer) *lplpD3DVertexBuffer = nullptr;
        return kDDERR_INVALIDPARAMS;
    }
    *lplpD3DVertexBuffer = nullptr;

    Dx7VertexBuffer* vb = nullptr;
    const HRESULT hr = Dx7VertexBuffer::Create(*lpVBDesc, &vb);
    if (FAILED(hr)) {
        return hr;
    }
    *lplpD3DVertexBuffer = vb;
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3D::EnumZBufferFormats(
    REFCLSID riidDevice,
    LPD3DENUMPIXELFORMATSCALLBACK lpEnumCallback,
    LPVOID lpContext
) {
    if (!lpEnumCallback) {
        return kDDERR_INVALIDPARAMS;
    }
    if (!IsSupportedDeviceGuid(riidDevice)) {
        return kD3DERR_INVALID_DEVICE;
    }

    static constexpr PixelFormat kZFormats[] = {
        PixelFormat::Z16,
        PixelFormat::Z24,
        PixelFormat::Z32,
    };

    for (PixelFormat zfmt : kZFormats) {
        DDPIXELFORMAT pf = MakePixelFormat(zfmt);
        if (lpEnumCallback(&pf, lpContext) == kD3DENUMRET_CANCEL) {
            break;
        }
    }

    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3D::EvictManagedTextures() {
    return kD3D_OK;
}

} // namespace bw::dx7
