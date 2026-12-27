#pragma once

#include <unknwn.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>

namespace bw::dx7 {

// Self-contained Win32 x86 DirectDraw 7 / Direct3D 7 COM ABI definitions.
// Independent of legacy DirectX 7 SDK headers.

// ---------------------------------------------------------------------------
// HRESULTs and Enumeration Return Codes
// ---------------------------------------------------------------------------

constexpr HRESULT kDD_OK = S_OK;
constexpr HRESULT kD3D_OK = S_OK;

constexpr HRESULT MakeDDHResult(DWORD code) noexcept {
    return static_cast<HRESULT>((1u << 31) | (0x0876u << 16) | (code & 0xFFFFu));
}

constexpr HRESULT kDDERR_GENERIC = E_FAIL;
constexpr HRESULT kDDERR_INVALIDPARAMS = E_INVALIDARG;
constexpr HRESULT kDDERR_OUTOFMEMORY = E_OUTOFMEMORY;
constexpr HRESULT kDDERR_UNSUPPORTED = E_NOTIMPL;
constexpr HRESULT kDDERR_NOINTERFACE = E_NOINTERFACE;

constexpr HRESULT kDDERR_INVALIDCAPS = MakeDDHResult(100);
constexpr HRESULT kDDERR_INVALIDMODE = MakeDDHResult(120);
constexpr HRESULT kDDERR_INVALIDOBJECT = MakeDDHResult(130);
constexpr HRESULT kDDERR_INVALIDPIXELFORMAT = MakeDDHResult(145);
constexpr HRESULT kDDERR_INVALIDRECT = MakeDDHResult(150);
constexpr HRESULT kDDERR_NOTFOUND = MakeDDHResult(255);
constexpr HRESULT kDDERR_SURFACEBUSY = MakeDDHResult(430);
constexpr HRESULT kDDERR_SURFACELOST = MakeDDHResult(450);
constexpr HRESULT kDDERR_WASSTILLDRAWING = MakeDDHResult(540);
constexpr HRESULT kDDERR_NOCLIPPERATTACHED = MakeDDHResult(568);
constexpr HRESULT kDDERR_HWNDALREADYSET = MakeDDHResult(571);
constexpr HRESULT kDDERR_HWNDSUBCLASSED = MakeDDHResult(572);
constexpr HRESULT kDDERR_IMPLICITLYCREATED = MakeDDHResult(588);
constexpr HRESULT kDDERR_NOEXCLUSIVEMODE = MakeDDHResult(225);
constexpr HRESULT kDDERR_EXCLUSIVEMODEALREADYSET = MakeDDHResult(581);

constexpr DWORD kDDENUMRET_CANCEL = 0;
constexpr DWORD kDDENUMRET_OK = 1;
constexpr HRESULT kD3DENUMRET_CANCEL = 0;
constexpr HRESULT kD3DENUMRET_OK = 1;

// ---------------------------------------------------------------------------
// DirectDraw Constants & Flags
// ---------------------------------------------------------------------------

constexpr DWORD kMAX_DDDEVICEID_STRING = 512;
constexpr DWORD kDD_ROP_SPACE = 256 / 32;

// DirectDrawEnumerateEx flags
constexpr DWORD kDDENUM_ATTACHEDSECONDARYDEVICES = 0x00000001u;
constexpr DWORD kDDENUM_DETACHEDSECONDARYDEVICES = 0x00000002u;
constexpr DWORD kDDENUM_NONDISPLAYDEVICES = 0x00000004u;

// EnumDisplayModes flags
constexpr DWORD kDDEDM_REFRESHRATES = 0x00000001u;
constexpr DWORD kDDEDM_STANDARDVGAMODES = 0x00000002u;

// SetCooperativeLevel flags
constexpr DWORD kDDSCL_FULLSCREEN = 0x00000001u;
constexpr DWORD kDDSCL_ALLOWREBOOT = 0x00000002u;
constexpr DWORD kDDSCL_NOWINDOWCHANGES = 0x00000004u;
constexpr DWORD kDDSCL_NORMAL = 0x00000008u;
constexpr DWORD kDDSCL_EXCLUSIVE = 0x00000010u;
constexpr DWORD kDDSCL_ALLOWMODEX = 0x00000040u;
constexpr DWORD kDDSCL_SETFOCUSWINDOW = 0x00000080u;
constexpr DWORD kDDSCL_SETDEVICEWINDOW = 0x00000100u;
constexpr DWORD kDDSCL_CREATEDEVICEWINDOW = 0x00000200u;
constexpr DWORD kDDSCL_MULTITHREADED = 0x00000400u;
constexpr DWORD kDDSCL_FPUSETUP = 0x00000800u;
constexpr DWORD kDDSCL_FPUPRESERVE = 0x00001000u;

// DDSURFACEDESC / DDSURFACEDESC2 dwFlags
constexpr DWORD kDDSD_CAPS = 0x00000001u;
constexpr DWORD kDDSD_HEIGHT = 0x00000002u;
constexpr DWORD kDDSD_WIDTH = 0x00000004u;
constexpr DWORD kDDSD_PITCH = 0x00000008u;
constexpr DWORD kDDSD_BACKBUFFERCOUNT = 0x00000020u;
constexpr DWORD kDDSD_ZBUFFERBITDEPTH = 0x00000040u;
constexpr DWORD kDDSD_ALPHABITDEPTH = 0x00000080u;
constexpr DWORD kDDSD_LPSURFACE = 0x00000800u;
constexpr DWORD kDDSD_PIXELFORMAT = 0x00001000u;
constexpr DWORD kDDSD_CKDESTOVERLAY = 0x00002000u;
constexpr DWORD kDDSD_CKDESTBLT = 0x00004000u;
constexpr DWORD kDDSD_CKSRCOVERLAY = 0x00008000u;
constexpr DWORD kDDSD_CKSRCBLT = 0x00010000u;
constexpr DWORD kDDSD_MIPMAPCOUNT = 0x00020000u;
constexpr DWORD kDDSD_REFRESHRATE = 0x00040000u;
constexpr DWORD kDDSD_LINEARSIZE = 0x00080000u;
constexpr DWORD kDDSD_TEXTURESTAGE = 0x00100000u;
constexpr DWORD kDDSD_FVF = 0x00200000u;

// DDSCAPS dwCaps
constexpr DWORD kDDSCAPS_ALPHA = 0x00000002u;
constexpr DWORD kDDSCAPS_BACKBUFFER = 0x00000004u;
constexpr DWORD kDDSCAPS_COMPLEX = 0x00000008u;
constexpr DWORD kDDSCAPS_FLIP = 0x00000010u;
constexpr DWORD kDDSCAPS_FRONTBUFFER = 0x00000020u;
constexpr DWORD kDDSCAPS_OFFSCREENPLAIN = 0x00000040u;
constexpr DWORD kDDSCAPS_OVERLAY = 0x00000080u;
constexpr DWORD kDDSCAPS_PALETTE = 0x00000100u;
constexpr DWORD kDDSCAPS_PRIMARYSURFACE = 0x00000200u;
constexpr DWORD kDDSCAPS_SYSTEMMEMORY = 0x00000800u;
constexpr DWORD kDDSCAPS_TEXTURE = 0x00001000u;
constexpr DWORD kDDSCAPS_3DDEVICE = 0x00002000u;
constexpr DWORD kDDSCAPS_VIDEOMEMORY = 0x00004000u;
constexpr DWORD kDDSCAPS_VISIBLE = 0x00008000u;
constexpr DWORD kDDSCAPS_WRITEONLY = 0x00010000u;
constexpr DWORD kDDSCAPS_ZBUFFER = 0x00020000u;
constexpr DWORD kDDSCAPS_OWNDC = 0x00040000u;
constexpr DWORD kDDSCAPS_LIVEVIDEO = 0x00080000u;
constexpr DWORD kDDSCAPS_HWCODEC = 0x00100000u;
constexpr DWORD kDDSCAPS_MODEX = 0x00200000u;
constexpr DWORD kDDSCAPS_MIPMAP = 0x00400000u;
constexpr DWORD kDDSCAPS_ALLOCONLOAD = 0x04000000u;
constexpr DWORD kDDSCAPS_VIDEOPORT = 0x08000000u;
constexpr DWORD kDDSCAPS_LOCALVIDMEM = 0x10000000u;
constexpr DWORD kDDSCAPS_NONLOCALVIDMEM = 0x20000000u;
constexpr DWORD kDDSCAPS_STANDARDVGAMODE = 0x40000000u;

// DDSCAPS2 dwCaps2
constexpr DWORD kDDSCAPS2_HARDWAREDEINTERLACE = 0x00000002u;
constexpr DWORD kDDSCAPS2_HINTDYNAMIC = 0x00000004u;
constexpr DWORD kDDSCAPS2_HINTSTATIC = 0x00000008u;
constexpr DWORD kDDSCAPS2_TEXTUREMANAGE = 0x00000010u;
constexpr DWORD kDDSCAPS2_OPAQUE = 0x00000080u;
constexpr DWORD kDDSCAPS2_HINTANTIALIASING = 0x00000100u;
constexpr DWORD kDDSCAPS2_CUBEMAP = 0x00000200u;
constexpr DWORD kDDSCAPS2_MIPMAPSUBLEVEL = 0x00010000u;
constexpr DWORD kDDSCAPS2_D3DTEXTUREMANAGE = 0x00020000u;
constexpr DWORD kDDSCAPS2_DONOTPERSIST = 0x00040000u;

// DDPIXELFORMAT dwFlags
constexpr DWORD kDDPF_ALPHAPIXELS = 0x00000001u;
constexpr DWORD kDDPF_ALPHA = 0x00000002u;
constexpr DWORD kDDPF_FOURCC = 0x00000004u;
constexpr DWORD kDDPF_PALETTEINDEXED8 = 0x00000020u;
constexpr DWORD kDDPF_RGB = 0x00000040u;
constexpr DWORD kDDPF_ZBUFFER = 0x00000400u;
constexpr DWORD kDDPF_STENCILBUFFER = 0x00004000u;

// DDCAPS flags
constexpr DWORD kDDCAPS_3D = 0x00000001u;
constexpr DWORD kDDCAPS_BLT = 0x00000040u;
constexpr DWORD kDDCAPS_BLTCOLORFILL = 0x04000000u;
constexpr DWORD kDDCAPS_BLTDEPTHFILL = 0x08000000u;
constexpr DWORD kDDCAPS_BLTSTRETCH = 0x00000200u;
constexpr DWORD kDDCAPS_COLORKEY = 0x00400000u;
constexpr DWORD kDDCAPS_GDI = 0x00000400u;
constexpr DWORD kDDCAPS_PALETTE = 0x00001000u;
constexpr DWORD kDDCAPS_ZBLTS = 0x00040000u;
constexpr DWORD kDDCAPS_CANBLTSYSMEM = 0x80000000u;

constexpr DWORD kDDCAPS2_CERTIFIED = 0x00000001u;
constexpr DWORD kDDCAPS2_NONLOCALVIDMEM = 0x00001000u;
constexpr DWORD kDDCAPS2_COPYFOURCC = 0x00008000u;
constexpr DWORD kDDCAPS2_CANRENDERWINDOWED = 0x00080000u;
constexpr DWORD kDDCAPS2_WIDESURFACES = 0x00004000u;

constexpr DWORD kDDCKEYCAPS_DESTBLT = 0x00000001u;
constexpr DWORD kDDCKEYCAPS_SRCBLT = 0x00000200u;

constexpr DWORD kDDFXCAPS_BLTALPHA = 0x00000001u;
constexpr DWORD kDDFXCAPS_BLTMIRRORLEFTRIGHT = 0x00000020u;
constexpr DWORD kDDFXCAPS_BLTMIRRORUPDOWN = 0x00000040u;
constexpr DWORD kDDFXCAPS_BLTSHRINKX = 0x00000100u;
constexpr DWORD kDDFXCAPS_BLTSHRINKY = 0x00000200u;
constexpr DWORD kDDFXCAPS_BLTSTRETCHX = 0x00000400u;
constexpr DWORD kDDFXCAPS_BLTSTRETCHY = 0x00000800u;

// Bit depth bitmask flags
constexpr DWORD kDDBD_8 = 0x00004000u;
constexpr DWORD kDDBD_16 = 0x00002000u;
constexpr DWORD kDDBD_24 = 0x00001000u;
constexpr DWORD kDDBD_32 = 0x00000800u;

// ColorKey, Blt, Flip, Lock flags
constexpr DWORD kDDCKEY_COLORSPACE = 0x00000001u;
constexpr DWORD kDDCKEY_DESTBLT = 0x00000002u;
constexpr DWORD kDDCKEY_DESTOVERLAY = 0x00000004u;
constexpr DWORD kDDCKEY_SRCBLT = 0x00000008u;
constexpr DWORD kDDCKEY_SRCOVERLAY = 0x00000010u;

constexpr DWORD kDDBLT_COLORFILL = 0x00000400u;
constexpr DWORD kDDBLT_DDFX = 0x00000800u;
constexpr DWORD kDDBLT_DEPTHFILL = 0x02000000u;
constexpr DWORD kDDBLT_KEYSRC = 0x00008000u;
constexpr DWORD kDDBLT_KEYSRCOVERRIDE = 0x00010000u;
constexpr DWORD kDDBLT_WAIT = 0x01000000u;

constexpr DWORD kDDFLIP_WAIT = 0x00000001u;
constexpr DWORD kDDFLIP_NOVSYNC = 0x00000008u;

constexpr DWORD kDDLOCK_WAIT = 0x00000001u;
constexpr DWORD kDDLOCK_READONLY = 0x00000010u;
constexpr DWORD kDDLOCK_WRITEONLY = 0x00000020u;
constexpr DWORD kDDLOCK_NOSYSLOCK = 0x00000800u;
constexpr DWORD kDDLOCK_DISCARDCONTENTS = 0x00002000u;
constexpr DWORD kDDLOCK_NOOVERWRITE = 0x00001000u;

// Direct3D 7 Clear / Device Caps / FVF constants
constexpr DWORD kD3DCLEAR_TARGET = 0x00000001u;
constexpr DWORD kD3DCLEAR_ZBUFFER = 0x00000002u;
constexpr DWORD kD3DCLEAR_STENCIL = 0x00000004u;

constexpr DWORD kD3DDEVCAPS_HWRASTERIZATION = 0x00080000u;
constexpr DWORD kD3DDEVCAPS_HWTRANSFORMANDLIGHT = 0x00100000u;

// ---------------------------------------------------------------------------
// DirectDraw Structs (exact Win32 x86 binary layouts)
// ---------------------------------------------------------------------------

struct DDCOLORKEY {
    DWORD dwColorSpaceLowValue;
    DWORD dwColorSpaceHighValue;
};
static_assert(sizeof(DDCOLORKEY) == 0x08, "DDCOLORKEY must be 0x08 bytes");

struct DDSCAPS {
    DWORD dwCaps;
};
static_assert(sizeof(DDSCAPS) == 0x04, "DDSCAPS must be 0x04 bytes");

struct DDSCAPS2 {
    DWORD dwCaps;
    DWORD dwCaps2;
    DWORD dwCaps3;
    union {
        DWORD dwCaps4;
        DWORD dwVolumeDepth;
    };
};
static_assert(sizeof(DDSCAPS2) == 0x10, "DDSCAPS2 must be 0x10 bytes");

struct DDSCAPSEX {
    DWORD dwCaps2;
    DWORD dwCaps3;
    union {
        DWORD dwCaps4;
        DWORD dwVolumeDepth;
    };
};
static_assert(sizeof(DDSCAPSEX) == 0x0C, "DDSCAPSEX must be 0x0C bytes");

struct DDPIXELFORMAT {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwFourCC;
    union {
        DWORD dwRGBBitCount;
        DWORD dwYUVBitCount;
        DWORD dwZBufferBitDepth;
        DWORD dwAlphaBitDepth;
        DWORD dwLuminanceBitCount;
        DWORD dwBumpBitCount;
    };
    union {
        DWORD dwRBitMask;
        DWORD dwYBitMask;
        DWORD dwStencilBitDepth;
        DWORD dwLuminanceBitMask;
        DWORD dwBumpDuBitMask;
    };
    union {
        DWORD dwGBitMask;
        DWORD dwUBitMask;
        DWORD dwZBitMask;
        DWORD dwBumpDvBitMask;
    };
    union {
        DWORD dwBBitMask;
        DWORD dwVBitMask;
        DWORD dwStencilBitMask;
        DWORD dwBumpLuminanceBitMask;
    };
    union {
        DWORD dwRGBAlphaBitMask;
        DWORD dwYUVAlphaBitMask;
        DWORD dwLuminanceAlphaBitMask;
        DWORD dwRGBZBitMask;
        DWORD dwYUVZBitMask;
    };
};
static_assert(sizeof(DDPIXELFORMAT) == 0x20, "DDPIXELFORMAT must be 0x20 bytes");
static_assert(offsetof(DDPIXELFORMAT, dwRGBBitCount) == 0x0C, "DDPIXELFORMAT::dwRGBBitCount offset");
static_assert(offsetof(DDPIXELFORMAT, dwRGBAlphaBitMask) == 0x1C, "DDPIXELFORMAT::dwRGBAlphaBitMask offset");

struct DDSURFACEDESC {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwHeight;
    DWORD dwWidth;
    union {
        LONG lPitch;
        DWORD dwLinearSize;
    };
    DWORD dwBackBufferCount;
    union {
        DWORD dwMipMapCount;
        DWORD dwZBufferBitDepth;
        DWORD dwRefreshRate;
    };
    DWORD dwAlphaBitDepth;
    DWORD dwReserved;
    LPVOID lpSurface;
    DDCOLORKEY ddckCKDestOverlay;
    DDCOLORKEY ddckCKDestBlt;
    DDCOLORKEY ddckCKSrcOverlay;
    DDCOLORKEY ddckCKSrcBlt;
    DDPIXELFORMAT ddpfPixelFormat;
    DDSCAPS ddsCaps;
};
static_assert(sizeof(DDSURFACEDESC) == 0x6C, "DDSURFACEDESC must be 0x6C bytes");
static_assert(offsetof(DDSURFACEDESC, dwHeight) == 0x08, "DDSURFACEDESC::dwHeight offset");
static_assert(offsetof(DDSURFACEDESC, dwWidth) == 0x0C, "DDSURFACEDESC::dwWidth offset");
static_assert(offsetof(DDSURFACEDESC, lpSurface) == 0x24, "DDSURFACEDESC::lpSurface offset");
static_assert(offsetof(DDSURFACEDESC, ddpfPixelFormat) == 0x48, "DDSURFACEDESC::ddpfPixelFormat offset");
static_assert(offsetof(DDSURFACEDESC, ddsCaps) == 0x68, "DDSURFACEDESC::ddsCaps offset");

struct DDSURFACEDESC2 {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwHeight;
    DWORD dwWidth;
    union {
        LONG lPitch;
        DWORD dwLinearSize;
    };
    union {
        DWORD dwBackBufferCount;
        DWORD dwDepth;
    };
    union {
        DWORD dwMipMapCount;
        DWORD dwRefreshRate;
        DWORD dwSrcVBHandle;
    };
    DWORD dwAlphaBitDepth;
    DWORD dwReserved;
    LPVOID lpSurface;
    union {
        DDCOLORKEY ddckCKDestOverlay;
        DWORD dwEmptyFaceColor;
    };
    DDCOLORKEY ddckCKDestBlt;
    DDCOLORKEY ddckCKSrcOverlay;
    DDCOLORKEY ddckCKSrcBlt;
    union {
        DDPIXELFORMAT ddpfPixelFormat;
        DWORD dwFVF;
    };
    DDSCAPS2 ddsCaps;
    DWORD dwTextureStage;
};
static_assert(sizeof(DDSURFACEDESC2) == 0x7C, "DDSURFACEDESC2 must be 0x7C bytes");
static_assert(offsetof(DDSURFACEDESC2, dwHeight) == 0x08, "DDSURFACEDESC2::dwHeight offset");
static_assert(offsetof(DDSURFACEDESC2, dwWidth) == 0x0C, "DDSURFACEDESC2::dwWidth offset");
static_assert(offsetof(DDSURFACEDESC2, lPitch) == 0x10, "DDSURFACEDESC2::lPitch offset");
static_assert(offsetof(DDSURFACEDESC2, lpSurface) == 0x24, "DDSURFACEDESC2::lpSurface offset");
static_assert(offsetof(DDSURFACEDESC2, ddpfPixelFormat) == 0x48, "DDSURFACEDESC2::ddpfPixelFormat offset");
static_assert(offsetof(DDSURFACEDESC2, ddsCaps) == 0x68, "DDSURFACEDESC2::ddsCaps offset");
static_assert(offsetof(DDSURFACEDESC2, dwTextureStage) == 0x78, "DDSURFACEDESC2::dwTextureStage offset");

struct DDCAPS {
    DWORD dwSize;
    DWORD dwCaps;
    DWORD dwCaps2;
    DWORD dwCKeyCaps;
    DWORD dwFXCaps;
    DWORD dwFXAlphaCaps;
    DWORD dwPalCaps;
    DWORD dwSVCaps;
    DWORD dwAlphaBltConstBitDepths;
    DWORD dwAlphaBltPixelBitDepths;
    DWORD dwAlphaBltSurfaceBitDepths;
    DWORD dwAlphaOverlayConstBitDepths;
    DWORD dwAlphaOverlayPixelBitDepths;
    DWORD dwAlphaOverlaySurfaceBitDepths;
    DWORD dwZBufferBitDepths;
    DWORD dwVidMemTotal;
    DWORD dwVidMemFree;
    DWORD dwMaxVisibleOverlays;
    DWORD dwCurrVisibleOverlays;
    DWORD dwNumFourCCCodes;
    DWORD dwAlignBoundarySrc;
    DWORD dwAlignSizeSrc;
    DWORD dwAlignBoundaryDest;
    DWORD dwAlignSizeDest;
    DWORD dwAlignStrideAlign;
    DWORD dwRops[kDD_ROP_SPACE];
    DDSCAPS ddsOldCaps;
    DWORD dwMinOverlayStretch;
    DWORD dwMaxOverlayStretch;
    DWORD dwMinLiveVideoStretch;
    DWORD dwMaxLiveVideoStretch;
    DWORD dwMinHwCodecStretch;
    DWORD dwMaxHwCodecStretch;
    DWORD dwReserved1;
    DWORD dwReserved2;
    DWORD dwReserved3;
    DWORD dwSVBCaps;
    DWORD dwSVBCKeyCaps;
    DWORD dwSVBFXCaps;
    DWORD dwSVBRops[kDD_ROP_SPACE];
    DWORD dwVSBCaps;
    DWORD dwVSBCKeyCaps;
    DWORD dwVSBFXCaps;
    DWORD dwVSBRops[kDD_ROP_SPACE];
    DWORD dwSSBCaps;
    DWORD dwSSBCKeyCaps;
    DWORD dwSSBFXCaps;
    DWORD dwSSBRops[kDD_ROP_SPACE];
    DWORD dwMaxVideoPorts;
    DWORD dwCurrVideoPorts;
    DWORD dwSVBCaps2;
    DWORD dwNLVBCaps;
    DWORD dwNLVBCaps2;
    DWORD dwNLVBCKeyCaps;
    DWORD dwNLVBFXCaps;
    DWORD dwNLVBRops[kDD_ROP_SPACE];
    DDSCAPS2 ddsCaps;
};
static_assert(sizeof(DDCAPS) == 0x17C, "DDCAPS (DX7) must be 0x17C bytes");
static_assert(offsetof(DDCAPS, dwVidMemTotal) == 0x3C, "DDCAPS::dwVidMemTotal offset");
static_assert(offsetof(DDCAPS, ddsOldCaps) == 0x84, "DDCAPS::ddsOldCaps offset");
static_assert(offsetof(DDCAPS, ddsCaps) == 0x16C, "DDCAPS::ddsCaps offset");

struct DDDEVICEIDENTIFIER2 {
    char szDriver[kMAX_DDDEVICEID_STRING];
    char szDescription[kMAX_DDDEVICEID_STRING];
    LARGE_INTEGER liDriverVersion;
    DWORD dwVendorId;
    DWORD dwDeviceId;
    DWORD dwSubSysId;
    DWORD dwRevision;
    GUID guidDeviceIdentifier;
    DWORD dwWHQLLevel;
};
static_assert(sizeof(DDDEVICEIDENTIFIER2) == 0x430, "DDDEVICEIDENTIFIER2 must be 0x430 bytes");
static_assert(offsetof(DDDEVICEIDENTIFIER2, szDescription) == 0x200, "DDDEVICEIDENTIFIER2::szDescription offset");
static_assert(offsetof(DDDEVICEIDENTIFIER2, liDriverVersion) == 0x400, "DDDEVICEIDENTIFIER2::liDriverVersion offset");
static_assert(offsetof(DDDEVICEIDENTIFIER2, guidDeviceIdentifier) == 0x418, "DDDEVICEIDENTIFIER2::guidDeviceIdentifier offset");

struct DDBLTFX {
    DWORD dwSize;
    DWORD dwDDFX;
    DWORD dwROP;
    DWORD dwDDROP;
    DWORD dwRotationAngle;
    DWORD dwZBufferOpCode;
    DWORD dwZBufferLow;
    DWORD dwZBufferHigh;
    DWORD dwZBufferBaseDest;
    DWORD dwZDestConstBitDepth;
    union {
        DWORD dwZDestConst;
        void* lpDDSZBufferDest;
    };
    DWORD dwZSrcConstBitDepth;
    union {
        DWORD dwZSrcConst;
        void* lpDDSZBufferSrc;
    };
    DWORD dwAlphaEdgeBlendBitDepth;
    DWORD dwAlphaEdgeBlend;
    DWORD dwReserved;
    DWORD dwAlphaDestConstBitDepth;
    union {
        DWORD dwAlphaDestConst;
        void* lpDDSAlphaDest;
    };
    DWORD dwAlphaSrcConstBitDepth;
    union {
        DWORD dwAlphaSrcConst;
        void* lpDDSAlphaSrc;
    };
    union {
        DWORD dwFillColor;
        DWORD dwFillDepth;
        DWORD dwFillPixel;
        void* lpDDSPattern;
    };
    DDCOLORKEY ddckDestColorkey;
    DDCOLORKEY ddckSrcColorkey;
};
static_assert(sizeof(DDBLTFX) == 0x64, "DDBLTFX must be 0x64 bytes");
static_assert(offsetof(DDBLTFX, dwFillColor) == 0x50, "DDBLTFX::dwFillColor offset");

struct DDBLTBATCH {
    LPRECT lprDest;
    void* lpDDSSrc;
    LPRECT lprSrc;
    DWORD dwFlags;
    DDBLTFX* lpDDBltFx;
};
static_assert(sizeof(DDBLTBATCH) == 0x14, "DDBLTBATCH must be 0x14 bytes");

struct DDOVERLAYFX {
    DWORD dwSize;
    DWORD dwAlphaEdgeBlendBitDepth;
    DWORD dwAlphaEdgeBlend;
    DWORD dwReserved;
    DWORD dwAlphaDestConstBitDepth;
    union {
        DWORD dwAlphaDestConst;
        void* lpDDSAlphaDest;
    };
    DWORD dwAlphaSrcConstBitDepth;
    union {
        DWORD dwAlphaSrcConst;
        void* lpDDSAlphaSrc;
    };
    DDCOLORKEY dckDestColorkey;
    DDCOLORKEY dckSrcColorkey;
    DWORD dwDDFX;
    DWORD dwFlags;
};
static_assert(sizeof(DDOVERLAYFX) == 0x38, "DDOVERLAYFX must be 0x38 bytes");

// ---------------------------------------------------------------------------
// Direct3D 7 Structs (exact Win32 x86 binary layouts)
// ---------------------------------------------------------------------------

struct D3DVECTOR {
    float x;
    float y;
    float z;
};
static_assert(sizeof(D3DVECTOR) == 0x0C, "D3DVECTOR must be 0x0C bytes");

struct D3DCOLORVALUE {
    float r;
    float g;
    float b;
    float a;
};
static_assert(sizeof(D3DCOLORVALUE) == 0x10, "D3DCOLORVALUE must be 0x10 bytes");

struct D3DMATRIX {
    float m[4][4];
};
static_assert(sizeof(D3DMATRIX) == 0x40, "D3DMATRIX must be 0x40 bytes");

struct D3DRECT {
    LONG x1;
    LONG y1;
    LONG x2;
    LONG y2;
};
static_assert(sizeof(D3DRECT) == 0x10, "D3DRECT must be 0x10 bytes");

struct D3DVIEWPORT7 {
    DWORD dwX;
    DWORD dwY;
    DWORD dwWidth;
    DWORD dwHeight;
    float dvMinZ;
    float dvMaxZ;
};
static_assert(sizeof(D3DVIEWPORT7) == 0x18, "D3DVIEWPORT7 must be 0x18 bytes");

struct D3DMATERIAL7 {
    D3DCOLORVALUE diffuse;
    D3DCOLORVALUE ambient;
    D3DCOLORVALUE specular;
    D3DCOLORVALUE emissive;
    float power;
};
static_assert(sizeof(D3DMATERIAL7) == 0x44, "D3DMATERIAL7 must be 0x44 bytes");

struct D3DLIGHT7 {
    DWORD dltType;
    D3DCOLORVALUE dcvDiffuse;
    D3DCOLORVALUE dcvSpecular;
    D3DCOLORVALUE dcvAmbient;
    D3DVECTOR dvPosition;
    D3DVECTOR dvDirection;
    float dvRange;
    float dvFalloff;
    float dvAttenuation0;
    float dvAttenuation1;
    float dvAttenuation2;
    float dvTheta;
    float dvPhi;
};
static_assert(sizeof(D3DLIGHT7) == 0x68, "D3DLIGHT7 must be 0x68 bytes");
static_assert(offsetof(D3DLIGHT7, dvDirection) == 0x40, "D3DLIGHT7::dvDirection offset");

struct D3DVERTEXBUFFERDESC {
    DWORD dwSize;
    DWORD dwCaps;
    DWORD dwFVF;
    DWORD dwNumVertices;
};
static_assert(sizeof(D3DVERTEXBUFFERDESC) == 0x10, "D3DVERTEXBUFFERDESC must be 0x10 bytes");

struct D3DCLIPSTATUS {
    DWORD dwFlags;
    DWORD dwStatus;
    float minx;
    float maxx;
    float miny;
    float maxy;
    float minz;
    float maxz;
};
static_assert(sizeof(D3DCLIPSTATUS) == 0x20, "D3DCLIPSTATUS must be 0x20 bytes");

struct D3DDP_PTRSTRIDE {
    LPVOID lpvData;
    DWORD dwStride;
};
static_assert(sizeof(D3DDP_PTRSTRIDE) == 0x08, "D3DDP_PTRSTRIDE must be 0x08 bytes");

struct D3DDRAWPRIMITIVESTRIDEDDATA {
    D3DDP_PTRSTRIDE position;
    D3DDP_PTRSTRIDE normal;
    D3DDP_PTRSTRIDE diffuse;
    D3DDP_PTRSTRIDE specular;
    D3DDP_PTRSTRIDE textureCoords[8];
};
static_assert(sizeof(D3DDRAWPRIMITIVESTRIDEDDATA) == 0x60, "D3DDRAWPRIMITIVESTRIDEDDATA must be 0x60 bytes");

struct D3DPRIMCAPS {
    DWORD dwSize;
    DWORD dwMiscCaps;
    DWORD dwRasterCaps;
    DWORD dwZCmpCaps;
    DWORD dwSrcBlendCaps;
    DWORD dwDestBlendCaps;
    DWORD dwAlphaCmpCaps;
    DWORD dwShadeCaps;
    DWORD dwTextureCaps;
    DWORD dwTextureFilterCaps;
    DWORD dwTextureBlendCaps;
    DWORD dwTextureAddressCaps;
    DWORD dwStippleWidth;
    DWORD dwStippleHeight;
};
static_assert(sizeof(D3DPRIMCAPS) == 0x38, "D3DPRIMCAPS must be 0x38 bytes");

struct D3DDEVICEDESC7 {
    DWORD dwDevCaps;
    D3DPRIMCAPS dpcLineCaps;
    D3DPRIMCAPS dpcTriCaps;
    DWORD dwDeviceRenderBitDepth;
    DWORD dwDeviceZBufferBitDepth;
    DWORD dwMinTextureWidth;
    DWORD dwMinTextureHeight;
    DWORD dwMaxTextureWidth;
    DWORD dwMaxTextureHeight;
    DWORD dwMaxTextureRepeat;
    DWORD dwMaxTextureAspectRatio;
    DWORD dwMaxAnisotropy;
    float dvGuardBandLeft;
    float dvGuardBandTop;
    float dvGuardBandRight;
    float dvGuardBandBottom;
    float dvExtentsAdjust;
    DWORD dwStencilCaps;
    DWORD dwFVFCaps;
    DWORD dwTextureOpCaps;
    WORD wMaxTextureBlendStages;
    WORD wMaxSimultaneousTextures;
    DWORD dwMaxActiveLights;
    float dvMaxVertexW;
    GUID deviceGUID;
    WORD wMaxUserClipPlanes;
    WORD wMaxVertexBlendMatrices;
    DWORD dwVertexProcessingCaps;
    DWORD dwReserved1;
    DWORD dwReserved2;
    DWORD dwReserved3;
    DWORD dwReserved4;
};
static_assert(sizeof(D3DDEVICEDESC7) == 0xEC, "D3DDEVICEDESC7 must be 0xEC bytes");
static_assert(offsetof(D3DDEVICEDESC7, dpcLineCaps) == 0x04, "D3DDEVICEDESC7::dpcLineCaps offset");
static_assert(offsetof(D3DDEVICEDESC7, dpcTriCaps) == 0x3C, "D3DDEVICEDESC7::dpcTriCaps offset");
static_assert(offsetof(D3DDEVICEDESC7, deviceGUID) == 0xC4, "D3DDEVICEDESC7::deviceGUID offset");
static_assert(offsetof(D3DDEVICEDESC7, dwVertexProcessingCaps) == 0xD8, "D3DDEVICEDESC7::dwVertexProcessingCaps offset");

// ---------------------------------------------------------------------------
// Forward Declarations & Callback Typedefs
// ---------------------------------------------------------------------------

struct IDirectDraw;
struct IDirectDraw2;
struct IDirectDraw7;
struct IDirectDrawSurface;
struct IDirectDrawSurface7;
struct IDirectDrawPalette;
struct IDirectDrawClipper;
struct IDirect3D7;
struct IDirect3DDevice7;
struct IDirect3DVertexBuffer7;

using LPDDENUMCALLBACKEXA = BOOL(WINAPI*)(GUID* lpGUID, LPSTR lpDriverDescription, LPSTR lpDriverName, LPVOID lpContext, HMONITOR hm);
using LPDDENUMMODESCALLBACK = HRESULT(WINAPI*)(DDSURFACEDESC* lpDDSurfaceDesc, LPVOID lpContext);
using LPDDENUMMODESCALLBACK2 = HRESULT(WINAPI*)(DDSURFACEDESC2* lpDDSurfaceDesc2, LPVOID lpContext);
using LPDDENUMSURFACESCALLBACK = HRESULT(WINAPI*)(IDirectDrawSurface* lpDDSurface, DDSURFACEDESC* lpDDSurfaceDesc, LPVOID lpContext);
using LPDDENUMSURFACESCALLBACK7 = HRESULT(WINAPI*)(IDirectDrawSurface7* lpDDSurface, DDSURFACEDESC2* lpDDSurfaceDesc2, LPVOID lpContext);
using LPD3DENUMDEVICESCALLBACK7 = HRESULT(CALLBACK*)(LPSTR lpDeviceDescription, LPSTR lpDeviceName, D3DDEVICEDESC7* lpD3DDeviceDesc, LPVOID lpContext);
using LPD3DENUMPIXELFORMATSCALLBACK = HRESULT(CALLBACK*)(DDPIXELFORMAT* lpDDPixFmt, LPVOID lpContext);

// ---------------------------------------------------------------------------
// COM Interfaces (exact Win32 x86 vtable slot order)
// ---------------------------------------------------------------------------

struct IDirectDrawClipper : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetClipList(LPRECT lpRect, LPRGNDATA lpClipList, LPDWORD lpdwSize) = 0; // +0x0C
    virtual HRESULT STDMETHODCALLTYPE GetHWnd(HWND* lphWnd) = 0;                                              // +0x10
    virtual HRESULT STDMETHODCALLTYPE Initialize(IDirectDraw* lpDD, DWORD dwFlags) = 0;                       // +0x14
    virtual HRESULT STDMETHODCALLTYPE IsClipListChanged(BOOL* lpbChanged) = 0;                                // +0x18
    virtual HRESULT STDMETHODCALLTYPE SetClipList(LPRGNDATA lpClipList, DWORD dwFlags) = 0;                   // +0x1C
    virtual HRESULT STDMETHODCALLTYPE SetHWnd(DWORD dwFlags, HWND hWnd) = 0;                                  // +0x20
};

struct IDirectDrawPalette : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetCaps(LPDWORD lpdwCaps) = 0;                                                       // +0x0C
    virtual HRESULT STDMETHODCALLTYPE GetEntries(DWORD dwFlags, DWORD dwBase, DWORD dwNumEntries, LPPALETTEENTRY lpEntries) = 0; // +0x10
    virtual HRESULT STDMETHODCALLTYPE Initialize(IDirectDraw* lpDD, DWORD dwFlags, LPPALETTEENTRY lpDDColorTable) = 0;     // +0x14
    virtual HRESULT STDMETHODCALLTYPE SetEntries(DWORD dwFlags, DWORD dwStartingEntry, DWORD dwCount, LPPALETTEENTRY lpEntries) = 0; // +0x18
};

struct IDirectDrawSurface : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE AddAttachedSurface(IDirectDrawSurface* lpDDSAttachedSurface) = 0;                              // +0x0C
    virtual HRESULT STDMETHODCALLTYPE AddOverlayDirtyRect(LPRECT lpRect) = 0;                                                        // +0x10
    virtual HRESULT STDMETHODCALLTYPE Blt(LPRECT lpDestRect, IDirectDrawSurface* lpDDSrcSurface, LPRECT lpSrcRect, DWORD dwFlags, DDBLTFX* lpDDBltFx) = 0; // +0x14
    virtual HRESULT STDMETHODCALLTYPE BltBatch(DDBLTBATCH* lpDDBltBatch, DWORD dwCount, DWORD dwFlags) = 0;                          // +0x18
    virtual HRESULT STDMETHODCALLTYPE BltFast(DWORD dwX, DWORD dwY, IDirectDrawSurface* lpDDSrcSurface, LPRECT lpSrcRect, DWORD dwTrans) = 0; // +0x1C
    virtual HRESULT STDMETHODCALLTYPE DeleteAttachedSurface(DWORD dwFlags, IDirectDrawSurface* lpDDSAttachedSurface) = 0;            // +0x20
    virtual HRESULT STDMETHODCALLTYPE EnumAttachedSurfaces(LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpEnumSurfacesCallback) = 0;   // +0x24
    virtual HRESULT STDMETHODCALLTYPE EnumOverlayZOrders(DWORD dwFlags, LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpfnCallback) = 0;// +0x28
    virtual HRESULT STDMETHODCALLTYPE Flip(IDirectDrawSurface* lpDDSurfaceTargetOverride, DWORD dwFlags) = 0;                        // +0x2C
    virtual HRESULT STDMETHODCALLTYPE GetAttachedSurface(DDSCAPS* lpDDSCaps, IDirectDrawSurface** lplpDDAttachedSurface) = 0;        // +0x30
    virtual HRESULT STDMETHODCALLTYPE GetBltStatus(DWORD dwFlags) = 0;                                                               // +0x34
    virtual HRESULT STDMETHODCALLTYPE GetCaps(DDSCAPS* lpDDSCaps) = 0;                                                               // +0x38
    virtual HRESULT STDMETHODCALLTYPE GetClipper(IDirectDrawClipper** lplpDDClipper) = 0;                                            // +0x3C
    virtual HRESULT STDMETHODCALLTYPE GetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) = 0;                                      // +0x40
    virtual HRESULT STDMETHODCALLTYPE GetDC(HDC* lphDC) = 0;                                                                         // +0x44
    virtual HRESULT STDMETHODCALLTYPE GetFlipStatus(DWORD dwFlags) = 0;                                                              // +0x48
    virtual HRESULT STDMETHODCALLTYPE GetOverlayPosition(LPLONG lplX, LPLONG lplY) = 0;                                              // +0x4C
    virtual HRESULT STDMETHODCALLTYPE GetPalette(IDirectDrawPalette** lplpDDPalette) = 0;                                            // +0x50
    virtual HRESULT STDMETHODCALLTYPE GetPixelFormat(DDPIXELFORMAT* lpDDPixelFormat) = 0;                                            // +0x54
    virtual HRESULT STDMETHODCALLTYPE GetSurfaceDesc(DDSURFACEDESC* lpDDSurfaceDesc) = 0;                                            // +0x58
    virtual HRESULT STDMETHODCALLTYPE Initialize(IDirectDraw* lpDD, DDSURFACEDESC* lpDDSurfaceDesc) = 0;                             // +0x5C
    virtual HRESULT STDMETHODCALLTYPE IsLost() = 0;                                                                                  // +0x60
    virtual HRESULT STDMETHODCALLTYPE Lock(LPRECT lpDestRect, DDSURFACEDESC* lpDDSurfaceDesc, DWORD dwFlags, HANDLE hEvent) = 0;     // +0x64
    virtual HRESULT STDMETHODCALLTYPE ReleaseDC(HDC hDC) = 0;                                                                        // +0x68
    virtual HRESULT STDMETHODCALLTYPE Restore() = 0;                                                                                 // +0x6C
    virtual HRESULT STDMETHODCALLTYPE SetClipper(IDirectDrawClipper* lpDDClipper) = 0;                                               // +0x70
    virtual HRESULT STDMETHODCALLTYPE SetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) = 0;                                      // +0x74
    virtual HRESULT STDMETHODCALLTYPE SetOverlayPosition(LONG lX, LONG lY) = 0;                                                      // +0x78
    virtual HRESULT STDMETHODCALLTYPE SetPalette(IDirectDrawPalette* lpDDPalette) = 0;                                               // +0x7C
    virtual HRESULT STDMETHODCALLTYPE Unlock(LPVOID lpSurfaceData) = 0;                                                              // +0x80
    virtual HRESULT STDMETHODCALLTYPE UpdateOverlay(LPRECT lpSrcRect, IDirectDrawSurface* lpDDDestSurface, LPRECT lpDestRect, DWORD dwFlags, DDOVERLAYFX* lpDDOverlayFx) = 0; // +0x84
    virtual HRESULT STDMETHODCALLTYPE UpdateOverlayDisplay(DWORD dwFlags) = 0;                                                       // +0x88
    virtual HRESULT STDMETHODCALLTYPE UpdateOverlayZOrder(DWORD dwFlags, IDirectDrawSurface* lpDDSReference) = 0;                    // +0x8C
};

struct IDirectDrawSurface7 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE AddAttachedSurface(IDirectDrawSurface7* lpDDSAttachedSurface) = 0;                              // +0x0C
    virtual HRESULT STDMETHODCALLTYPE AddOverlayDirtyRect(LPRECT lpRect) = 0;                                                         // +0x10
    virtual HRESULT STDMETHODCALLTYPE Blt(LPRECT lpDestRect, IDirectDrawSurface7* lpDDSrcSurface, LPRECT lpSrcRect, DWORD dwFlags, DDBLTFX* lpDDBltFx) = 0; // +0x14
    virtual HRESULT STDMETHODCALLTYPE BltBatch(DDBLTBATCH* lpDDBltBatch, DWORD dwCount, DWORD dwFlags) = 0;                           // +0x18
    virtual HRESULT STDMETHODCALLTYPE BltFast(DWORD dwX, DWORD dwY, IDirectDrawSurface7* lpDDSrcSurface, LPRECT lpSrcRect, DWORD dwTrans) = 0; // +0x1C
    virtual HRESULT STDMETHODCALLTYPE DeleteAttachedSurface(DWORD dwFlags, IDirectDrawSurface7* lpDDSAttachedSurface) = 0;            // +0x20
    virtual HRESULT STDMETHODCALLTYPE EnumAttachedSurfaces(LPVOID lpContext, LPDDENUMSURFACESCALLBACK7 lpEnumSurfacesCallback) = 0;   // +0x24
    virtual HRESULT STDMETHODCALLTYPE EnumOverlayZOrders(DWORD dwFlags, LPVOID lpContext, LPDDENUMSURFACESCALLBACK7 lpfnCallback) = 0;// +0x28
    virtual HRESULT STDMETHODCALLTYPE Flip(IDirectDrawSurface7* lpDDSurfaceTargetOverride, DWORD dwFlags) = 0;                        // +0x2C
    virtual HRESULT STDMETHODCALLTYPE GetAttachedSurface(DDSCAPS2* lpDDSCaps, IDirectDrawSurface7** lplpDDAttachedSurface) = 0;       // +0x30
    virtual HRESULT STDMETHODCALLTYPE GetBltStatus(DWORD dwFlags) = 0;                                                                // +0x34
    virtual HRESULT STDMETHODCALLTYPE GetCaps(DDSCAPS2* lpDDSCaps) = 0;                                                               // +0x38
    virtual HRESULT STDMETHODCALLTYPE GetClipper(IDirectDrawClipper** lplpDDClipper) = 0;                                             // +0x3C
    virtual HRESULT STDMETHODCALLTYPE GetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) = 0;                                       // +0x40
    virtual HRESULT STDMETHODCALLTYPE GetDC(HDC* lphDC) = 0;                                                                          // +0x44
    virtual HRESULT STDMETHODCALLTYPE GetFlipStatus(DWORD dwFlags) = 0;                                                               // +0x48
    virtual HRESULT STDMETHODCALLTYPE GetOverlayPosition(LPLONG lplX, LPLONG lplY) = 0;                                               // +0x4C
    virtual HRESULT STDMETHODCALLTYPE GetPalette(IDirectDrawPalette** lplpDDPalette) = 0;                                             // +0x50
    virtual HRESULT STDMETHODCALLTYPE GetPixelFormat(DDPIXELFORMAT* lpDDPixelFormat) = 0;                                             // +0x54
    virtual HRESULT STDMETHODCALLTYPE GetSurfaceDesc(DDSURFACEDESC2* lpDDSurfaceDesc2) = 0;                                           // +0x58
    virtual HRESULT STDMETHODCALLTYPE Initialize(IDirectDraw* lpDD, DDSURFACEDESC2* lpDDSurfaceDesc2) = 0;                            // +0x5C
    virtual HRESULT STDMETHODCALLTYPE IsLost() = 0;                                                                                   // +0x60
    virtual HRESULT STDMETHODCALLTYPE Lock(LPRECT lpDestRect, DDSURFACEDESC2* lpDDSurfaceDesc2, DWORD dwFlags, HANDLE hEvent) = 0;    // +0x64
    virtual HRESULT STDMETHODCALLTYPE ReleaseDC(HDC hDC) = 0;                                                                         // +0x68
    virtual HRESULT STDMETHODCALLTYPE Restore() = 0;                                                                                  // +0x6C
    virtual HRESULT STDMETHODCALLTYPE SetClipper(IDirectDrawClipper* lpDDClipper) = 0;                                                // +0x70
    virtual HRESULT STDMETHODCALLTYPE SetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) = 0;                                       // +0x74
    virtual HRESULT STDMETHODCALLTYPE SetOverlayPosition(LONG lX, LONG lY) = 0;                                                       // +0x78
    virtual HRESULT STDMETHODCALLTYPE SetPalette(IDirectDrawPalette* lpDDPalette) = 0;                                                // +0x7C
    virtual HRESULT STDMETHODCALLTYPE Unlock(LPRECT lpRect) = 0;                                                                      // +0x80
    virtual HRESULT STDMETHODCALLTYPE UpdateOverlay(LPRECT lpSrcRect, IDirectDrawSurface7* lpDDDestSurface, LPRECT lpDestRect, DWORD dwFlags, DDOVERLAYFX* lpDDOverlayFx) = 0; // +0x84
    virtual HRESULT STDMETHODCALLTYPE UpdateOverlayDisplay(DWORD dwFlags) = 0;                                                        // +0x88
    virtual HRESULT STDMETHODCALLTYPE UpdateOverlayZOrder(DWORD dwFlags, IDirectDrawSurface7* lpDDSReference) = 0;                    // +0x8C
    virtual HRESULT STDMETHODCALLTYPE GetDDInterface(LPVOID* lplpDD) = 0;                                                             // +0x90
    virtual HRESULT STDMETHODCALLTYPE PageLock(DWORD dwFlags) = 0;                                                                    // +0x94
    virtual HRESULT STDMETHODCALLTYPE PageUnlock(DWORD dwFlags) = 0;                                                                  // +0x98
    virtual HRESULT STDMETHODCALLTYPE SetSurfaceDesc(DDSURFACEDESC2* lpddsd2, DWORD dwFlags) = 0;                                     // +0x9C
    virtual HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guidTag, LPVOID lpData, DWORD cbSize, DWORD dwFlags) = 0;                // +0xA0
    virtual HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guidTag, LPVOID lpBuffer, LPDWORD lpcbBufferSize) = 0;                   // +0xA4
    virtual HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guidTag) = 0;                                                           // +0xA8
    virtual HRESULT STDMETHODCALLTYPE GetUniquenessValue(LPDWORD lpValue) = 0;                                                        // +0xAC
    virtual HRESULT STDMETHODCALLTYPE ChangeUniquenessValue() = 0;                                                                    // +0xB0
    virtual HRESULT STDMETHODCALLTYPE SetPriority(DWORD dwPriority) = 0;                                                              // +0xB4
    virtual HRESULT STDMETHODCALLTYPE GetPriority(LPDWORD lpdwPriority) = 0;                                                          // +0xB8
    virtual HRESULT STDMETHODCALLTYPE SetLOD(DWORD dwMaxLOD) = 0;                                                                     // +0xBC
    virtual HRESULT STDMETHODCALLTYPE GetLOD(LPDWORD lpdwMaxLOD) = 0;                                                                 // +0xC0
};

struct IDirectDraw : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Compact() = 0;                                                                                             // +0x0C
    virtual HRESULT STDMETHODCALLTYPE CreateClipper(DWORD dwFlags, IDirectDrawClipper** lplpDDClipper, IUnknown* pUnkOuter) = 0;                 // +0x10
    virtual HRESULT STDMETHODCALLTYPE CreatePalette(DWORD dwFlags, LPPALETTEENTRY lpDDColorArray, IDirectDrawPalette** lplpDDPalette, IUnknown* pUnkOuter) = 0; // +0x14
    virtual HRESULT STDMETHODCALLTYPE CreateSurface(DDSURFACEDESC* lpDDSurfaceDesc, IDirectDrawSurface** lplpDDSurface, IUnknown* pUnkOuter) = 0;// +0x18
    virtual HRESULT STDMETHODCALLTYPE DuplicateSurface(IDirectDrawSurface* lpDDSurface, IDirectDrawSurface** lplpDupDDSurface) = 0;              // +0x1C
    virtual HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD dwFlags, DDSURFACEDESC* lpDDSurfaceDesc, LPVOID lpContext, LPDDENUMMODESCALLBACK lpEnumModesCallback) = 0; // +0x20
    virtual HRESULT STDMETHODCALLTYPE EnumSurfaces(DWORD dwFlags, DDSURFACEDESC* lpDDSD, LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpEnumSurfacesCallback) = 0; // +0x24
    virtual HRESULT STDMETHODCALLTYPE FlipToGDISurface() = 0;                                                                                    // +0x28
    virtual HRESULT STDMETHODCALLTYPE GetCaps(DDCAPS* lpDDDriverCaps, DDCAPS* lpDDHELCaps) = 0;                                                  // +0x2C
    virtual HRESULT STDMETHODCALLTYPE GetDisplayMode(DDSURFACEDESC* lpDDSurfaceDesc) = 0;                                                        // +0x30
    virtual HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD lpNumCodes, LPDWORD lpCodes) = 0;                                                   // +0x34
    virtual HRESULT STDMETHODCALLTYPE GetGDISurface(IDirectDrawSurface** lplpGDIDDSSurface) = 0;                                                 // +0x38
    virtual HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD lpdwFrequency) = 0;                                                            // +0x3C
    virtual HRESULT STDMETHODCALLTYPE GetScanLine(LPDWORD lpdwScanLine) = 0;                                                                     // +0x40
    virtual HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(LPBOOL lpbIsInVB) = 0;                                                              // +0x44
    virtual HRESULT STDMETHODCALLTYPE Initialize(GUID* lpGUID) = 0;                                                                              // +0x48
    virtual HRESULT STDMETHODCALLTYPE RestoreDisplayMode() = 0;                                                                                  // +0x4C
    virtual HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hWnd, DWORD dwFlags) = 0;                                                         // +0x50
    virtual HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD dwWidth, DWORD dwHeight, DWORD dwBPP) = 0;                                            // +0x54
    virtual HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD dwFlags, HANDLE hEvent) = 0;                                                    // +0x58
};

struct IDirectDraw2 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Compact() = 0;                                                                                             // +0x0C
    virtual HRESULT STDMETHODCALLTYPE CreateClipper(DWORD dwFlags, IDirectDrawClipper** lplpDDClipper, IUnknown* pUnkOuter) = 0;                 // +0x10
    virtual HRESULT STDMETHODCALLTYPE CreatePalette(DWORD dwFlags, LPPALETTEENTRY lpDDColorArray, IDirectDrawPalette** lplpDDPalette, IUnknown* pUnkOuter) = 0; // +0x14
    virtual HRESULT STDMETHODCALLTYPE CreateSurface(DDSURFACEDESC* lpDDSurfaceDesc, IDirectDrawSurface** lplpDDSurface, IUnknown* pUnkOuter) = 0;// +0x18
    virtual HRESULT STDMETHODCALLTYPE DuplicateSurface(IDirectDrawSurface* lpDDSurface, IDirectDrawSurface** lplpDupDDSurface) = 0;              // +0x1C
    virtual HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD dwFlags, DDSURFACEDESC* lpDDSurfaceDesc, LPVOID lpContext, LPDDENUMMODESCALLBACK lpEnumModesCallback) = 0; // +0x20
    virtual HRESULT STDMETHODCALLTYPE EnumSurfaces(DWORD dwFlags, DDSURFACEDESC* lpDDSD, LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpEnumSurfacesCallback) = 0; // +0x24
    virtual HRESULT STDMETHODCALLTYPE FlipToGDISurface() = 0;                                                                                    // +0x28
    virtual HRESULT STDMETHODCALLTYPE GetCaps(DDCAPS* lpDDDriverCaps, DDCAPS* lpDDHELCaps) = 0;                                                  // +0x2C
    virtual HRESULT STDMETHODCALLTYPE GetDisplayMode(DDSURFACEDESC* lpDDSurfaceDesc) = 0;                                                        // +0x30
    virtual HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD lpNumCodes, LPDWORD lpCodes) = 0;                                                   // +0x34
    virtual HRESULT STDMETHODCALLTYPE GetGDISurface(IDirectDrawSurface** lplpGDIDDSSurface) = 0;                                                 // +0x38
    virtual HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD lpdwFrequency) = 0;                                                            // +0x3C
    virtual HRESULT STDMETHODCALLTYPE GetScanLine(LPDWORD lpdwScanLine) = 0;                                                                     // +0x40
    virtual HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(LPBOOL lpbIsInVB) = 0;                                                              // +0x44
    virtual HRESULT STDMETHODCALLTYPE Initialize(GUID* lpGUID) = 0;                                                                              // +0x48
    virtual HRESULT STDMETHODCALLTYPE RestoreDisplayMode() = 0;                                                                                  // +0x4C
    virtual HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hWnd, DWORD dwFlags) = 0;                                                         // +0x50
    virtual HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD dwWidth, DWORD dwHeight, DWORD dwBPP, DWORD dwRefreshRate, DWORD dwFlags) = 0;        // +0x54
    virtual HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD dwFlags, HANDLE hEvent) = 0;                                                    // +0x58
    virtual HRESULT STDMETHODCALLTYPE GetAvailableVidMem(DDSCAPS* lpDDSCaps, LPDWORD lpdwTotal, LPDWORD lpdwFree) = 0;                           // +0x5C
};

struct IDirectDraw7 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Compact() = 0;                                                                                                // +0x0C
    virtual HRESULT STDMETHODCALLTYPE CreateClipper(DWORD dwFlags, IDirectDrawClipper** lplpDDClipper, IUnknown* pUnkOuter) = 0;                    // +0x10
    virtual HRESULT STDMETHODCALLTYPE CreatePalette(DWORD dwFlags, LPPALETTEENTRY lpDDColorArray, IDirectDrawPalette** lplpDDPalette, IUnknown* pUnkOuter) = 0; // +0x14
    virtual HRESULT STDMETHODCALLTYPE CreateSurface(DDSURFACEDESC2* lpDDSurfaceDesc2, IDirectDrawSurface7** lplpDDSurface, IUnknown* pUnkOuter) = 0;// +0x18
    virtual HRESULT STDMETHODCALLTYPE DuplicateSurface(IDirectDrawSurface7* lpDDSurface, IDirectDrawSurface7** lplpDupDDSurface) = 0;               // +0x1C
    virtual HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD dwFlags, DDSURFACEDESC2* lpDDSurfaceDesc2, LPVOID lpContext, LPDDENUMMODESCALLBACK2 lpEnumModesCallback) = 0; // +0x20
    virtual HRESULT STDMETHODCALLTYPE EnumSurfaces(DWORD dwFlags, DDSURFACEDESC2* lpDDSD2, LPVOID lpContext, LPDDENUMSURFACESCALLBACK7 lpEnumSurfacesCallback) = 0; // +0x24
    virtual HRESULT STDMETHODCALLTYPE FlipToGDISurface() = 0;                                                                                       // +0x28
    virtual HRESULT STDMETHODCALLTYPE GetCaps(DDCAPS* lpDDDriverCaps, DDCAPS* lpDDHELCaps) = 0;                                                     // +0x2C
    virtual HRESULT STDMETHODCALLTYPE GetDisplayMode(DDSURFACEDESC2* lpDDSurfaceDesc2) = 0;                                                         // +0x30
    virtual HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD lpNumCodes, LPDWORD lpCodes) = 0;                                                      // +0x34
    virtual HRESULT STDMETHODCALLTYPE GetGDISurface(IDirectDrawSurface7** lplpGDIDDSSurface) = 0;                                                   // +0x38
    virtual HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD lpdwFrequency) = 0;                                                               // +0x3C
    virtual HRESULT STDMETHODCALLTYPE GetScanLine(LPDWORD lpdwScanLine) = 0;                                                                        // +0x40
    virtual HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(LPBOOL lpbIsInVB) = 0;                                                                 // +0x44
    virtual HRESULT STDMETHODCALLTYPE Initialize(GUID* lpGUID) = 0;                                                                                 // +0x48
    virtual HRESULT STDMETHODCALLTYPE RestoreDisplayMode() = 0;                                                                                     // +0x4C
    virtual HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hWnd, DWORD dwFlags) = 0;                                                            // +0x50
    virtual HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD dwWidth, DWORD dwHeight, DWORD dwBPP, DWORD dwRefreshRate, DWORD dwFlags) = 0;           // +0x54
    virtual HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD dwFlags, HANDLE hEvent) = 0;                                                       // +0x58
    virtual HRESULT STDMETHODCALLTYPE GetAvailableVidMem(DDSCAPS2* lpDDSCaps2, LPDWORD lpdwTotal, LPDWORD lpdwFree) = 0;                            // +0x5C
    virtual HRESULT STDMETHODCALLTYPE GetSurfaceFromDC(HDC hdc, IDirectDrawSurface7** lpDDS) = 0;                                                   // +0x60
    virtual HRESULT STDMETHODCALLTYPE RestoreAllSurfaces() = 0;                                                                                     // +0x64
    virtual HRESULT STDMETHODCALLTYPE TestCooperativeLevel() = 0;                                                                                   // +0x68
    virtual HRESULT STDMETHODCALLTYPE GetDeviceIdentifier(DDDEVICEIDENTIFIER2* lpdddi, DWORD dwFlags) = 0;                                          // +0x6C
    virtual HRESULT STDMETHODCALLTYPE StartModeTest(LPSIZE lpModesToTest, DWORD dwNumEntries, DWORD dwFlags) = 0;                                   // +0x70
    virtual HRESULT STDMETHODCALLTYPE EvaluateMode(DWORD dwFlags, DWORD* pSecondsUntilTimeout) = 0;                                                 // +0x74
};

struct IDirect3D7 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE EnumDevices(LPD3DENUMDEVICESCALLBACK7 lpEnumDevicesCallback, LPVOID lpUserArg) = 0;                   // +0x0C
    virtual HRESULT STDMETHODCALLTYPE CreateDevice(REFCLSID rclsid, IDirectDrawSurface7* lpDDS, IDirect3DDevice7** lplpD3DDevice) = 0;      // +0x10
    virtual HRESULT STDMETHODCALLTYPE CreateVertexBuffer(D3DVERTEXBUFFERDESC* lpVBDesc, IDirect3DVertexBuffer7** lplpD3DVertexBuffer, DWORD dwFlags) = 0; // +0x14
    virtual HRESULT STDMETHODCALLTYPE EnumZBufferFormats(REFCLSID riidDevice, LPD3DENUMPIXELFORMATSCALLBACK lpEnumCallback, LPVOID lpContext) = 0; // +0x18
    virtual HRESULT STDMETHODCALLTYPE EvictManagedTextures() = 0;                                                                           // +0x1C
};

struct IDirect3DDevice7 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetCaps(D3DDEVICEDESC7* lpD3DDevDesc) = 0;                                                            // +0x0C
    virtual HRESULT STDMETHODCALLTYPE EnumTextureFormats(LPD3DENUMPIXELFORMATSCALLBACK lpd3dEnumPixelProc, LPVOID lpArg) = 0;               // +0x10
    virtual HRESULT STDMETHODCALLTYPE BeginScene() = 0;                                                                                     // +0x14
    virtual HRESULT STDMETHODCALLTYPE EndScene() = 0;                                                                                       // +0x18
    virtual HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D7** lplpD3D) = 0;                                                                // +0x1C
    virtual HRESULT STDMETHODCALLTYPE SetRenderTarget(IDirectDrawSurface7* lpNewRenderTarget, DWORD dwFlags) = 0;                           // +0x20
    virtual HRESULT STDMETHODCALLTYPE GetRenderTarget(IDirectDrawSurface7** lplpRenderTarget) = 0;                                          // +0x24
    virtual HRESULT STDMETHODCALLTYPE Clear(DWORD dwCount, D3DRECT* lpRects, DWORD dwFlags, DWORD dwColor, float dvZ, DWORD dwStencil) = 0; // +0x28
    virtual HRESULT STDMETHODCALLTYPE SetTransform(DWORD dtstTransformStateType, D3DMATRIX* lpD3DMatrix) = 0;                               // +0x2C
    virtual HRESULT STDMETHODCALLTYPE GetTransform(DWORD dtstTransformStateType, D3DMATRIX* lpD3DMatrix) = 0;                               // +0x30
    virtual HRESULT STDMETHODCALLTYPE SetViewport(D3DVIEWPORT7* lpViewport) = 0;                                                            // +0x34
    virtual HRESULT STDMETHODCALLTYPE MultiplyTransform(DWORD dtstTransformStateType, D3DMATRIX* lpD3DMatrix) = 0;                          // +0x38
    virtual HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT7* lpViewport) = 0;                                                            // +0x3C
    virtual HRESULT STDMETHODCALLTYPE SetMaterial(D3DMATERIAL7* lpMaterial) = 0;                                                            // +0x40
    virtual HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL7* lpMaterial) = 0;                                                            // +0x44
    virtual HRESULT STDMETHODCALLTYPE SetLight(DWORD dwLightIndex, D3DLIGHT7* lpLight) = 0;                                                 // +0x48
    virtual HRESULT STDMETHODCALLTYPE GetLight(DWORD dwLightIndex, D3DLIGHT7* lpLight) = 0;                                                 // +0x4C
    virtual HRESULT STDMETHODCALLTYPE SetRenderState(DWORD dwRenderStateType, DWORD dwRenderState) = 0;                                     // +0x50
    virtual HRESULT STDMETHODCALLTYPE GetRenderState(DWORD dwRenderStateType, LPDWORD lpdwRenderState) = 0;                                 // +0x54
    virtual HRESULT STDMETHODCALLTYPE BeginStateBlock() = 0;                                                                                // +0x58
    virtual HRESULT STDMETHODCALLTYPE EndStateBlock(LPDWORD lpdwBlockHandle) = 0;                                                           // +0x5C
    virtual HRESULT STDMETHODCALLTYPE PreLoad(IDirectDrawSurface7* lpddsTexture) = 0;                                                       // +0x60
    virtual HRESULT STDMETHODCALLTYPE DrawPrimitive(DWORD dptPrimitiveType, DWORD dwVertexTypeDesc, LPVOID lpvVertices, DWORD dwVertexCount, DWORD dwFlags) = 0; // +0x64
    virtual HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(DWORD d3dptPrimitiveType, DWORD dwVertexTypeDesc, LPVOID lpvVertices, DWORD dwVertexCount, LPWORD lpwIndices, DWORD dwIndexCount, DWORD dwFlags) = 0; // +0x68
    virtual HRESULT STDMETHODCALLTYPE SetClipStatus(D3DCLIPSTATUS* lpD3DClipStatus) = 0;                                                    // +0x6C
    virtual HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS* lpD3DClipStatus) = 0;                                                    // +0x70
    virtual HRESULT STDMETHODCALLTYPE DrawPrimitiveStrided(DWORD dptPrimitiveType, DWORD dwVertexTypeDesc, D3DDRAWPRIMITIVESTRIDEDDATA* lpVertexArray, DWORD dwVertexCount, DWORD dwFlags) = 0; // +0x74
    virtual HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveStrided(DWORD dptPrimitiveType, DWORD dwVertexTypeDesc, D3DDRAWPRIMITIVESTRIDEDDATA* lpVertexArray, DWORD dwVertexCount, LPWORD lpwIndices, DWORD dwIndexCount, DWORD dwFlags) = 0; // +0x78
    virtual HRESULT STDMETHODCALLTYPE DrawPrimitiveVB(DWORD d3dptPrimitiveType, IDirect3DVertexBuffer7* lpd3dVertexBuffer, DWORD dwStartVertex, DWORD dwNumVertices, DWORD dwFlags) = 0; // +0x7C
    virtual HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveVB(DWORD d3dptPrimitiveType, IDirect3DVertexBuffer7* lpd3dVertexBuffer, DWORD dwStartVertex, DWORD dwNumVertices, LPWORD lpwIndices, DWORD dwIndexCount, DWORD dwFlags) = 0; // +0x80
    virtual HRESULT STDMETHODCALLTYPE ComputeSphereVisibility(D3DVECTOR* lpCenters, float* lpRadii, DWORD dwNumSpheres, DWORD dwFlags, LPDWORD lpdwReturnValues) = 0; // +0x84
    virtual HRESULT STDMETHODCALLTYPE GetTexture(DWORD dwStage, IDirectDrawSurface7** lplpTexture) = 0;                                     // +0x88
    virtual HRESULT STDMETHODCALLTYPE SetTexture(DWORD dwStage, IDirectDrawSurface7* lpTexture) = 0;                                        // +0x8C
    virtual HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD dwStage, DWORD dwState, LPDWORD lpdwValue) = 0;                            // +0x90
    virtual HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD dwStage, DWORD dwState, DWORD dwValue) = 0;                                // +0x94
    virtual HRESULT STDMETHODCALLTYPE ValidateDevice(LPDWORD lpdwPasses) = 0;                                                               // +0x98
    virtual HRESULT STDMETHODCALLTYPE ApplyStateBlock(DWORD dwBlockHandle) = 0;                                                             // +0x9C
    virtual HRESULT STDMETHODCALLTYPE CaptureStateBlock(DWORD dwBlockHandle) = 0;                                                           // +0xA0
    virtual HRESULT STDMETHODCALLTYPE DeleteStateBlock(DWORD dwBlockHandle) = 0;                                                            // +0xA4
    virtual HRESULT STDMETHODCALLTYPE CreateStateBlock(DWORD d3dsbtype, LPDWORD lpdwBlockHandle) = 0;                                       // +0xA8
    virtual HRESULT STDMETHODCALLTYPE Load(IDirectDrawSurface7* lpDestTex, LPPOINT lpDestPoint, IDirectDrawSurface7* lpSrcTex, LPRECT lprcSrcRect, DWORD dwFlags) = 0; // +0xAC
    virtual HRESULT STDMETHODCALLTYPE LightEnable(DWORD dwLightIndex, BOOL bEnable) = 0;                                                    // +0xB0
    virtual HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD dwLightIndex, BOOL* pbEnable) = 0;                                               // +0xB4
    virtual HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD dwIndex, float* pPlaneEquation) = 0;                                               // +0xB8
    virtual HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD dwIndex, float* pPlaneEquation) = 0;                                               // +0xBC
    virtual HRESULT STDMETHODCALLTYPE GetInfo(DWORD dwDevInfoID, LPVOID pDevInfoStruct, DWORD dwSize) = 0;                                  // +0xC0
};

struct IDirect3DVertexBuffer7 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Lock(DWORD dwFlags, LPVOID* lplpData, LPDWORD lpdwSize) = 0;                                          // +0x0C
    virtual HRESULT STDMETHODCALLTYPE Unlock() = 0;                                                                                         // +0x10
    virtual HRESULT STDMETHODCALLTYPE ProcessVertices(DWORD dwVertexOp, DWORD dwDestIndex, DWORD dwCount, IDirect3DVertexBuffer7* lpSrcBuffer, DWORD dwSrcIndex, IDirect3DDevice7* lpD3DDevice, DWORD dwFlags) = 0; // +0x14
    virtual HRESULT STDMETHODCALLTYPE GetVertexBufferDesc(D3DVERTEXBUFFERDESC* lpVBDesc) = 0;                                               // +0x18
    virtual HRESULT STDMETHODCALLTYPE Optimize(IDirect3DDevice7* lpD3DDevice, DWORD dwFlags) = 0;                                           // +0x1C
    virtual HRESULT STDMETHODCALLTYPE ProcessVerticesStrided(DWORD dwVertexOp, DWORD dwDestIndex, DWORD dwCount, D3DDRAWPRIMITIVESTRIDEDDATA* lpVertexArray, DWORD dwSrcIndex, IDirect3DDevice7* lpD3DDevice, DWORD dwFlags) = 0; // +0x20
};

} // namespace bw::dx7
