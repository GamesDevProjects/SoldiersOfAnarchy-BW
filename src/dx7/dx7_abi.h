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

constexpr HRESULT kDDERR_CANNOTATTACHSURFACE = MakeDDHResult(10);
constexpr HRESULT kDDERR_CANNOTDETACHSURFACE = MakeDDHResult(20);
constexpr HRESULT kDDERR_INVALIDCAPS = MakeDDHResult(100);
constexpr HRESULT kDDERR_INVALIDCLIPLIST = MakeDDHResult(110);
constexpr HRESULT kDDERR_INVALIDMODE = MakeDDHResult(120);
constexpr HRESULT kDDERR_INVALIDOBJECT = MakeDDHResult(130);
constexpr HRESULT kDDERR_INVALIDPIXELFORMAT = MakeDDHResult(145);
constexpr HRESULT kDDERR_INVALIDRECT = MakeDDHResult(150);
constexpr HRESULT kDDERR_LOCKEDSURFACES = MakeDDHResult(160);
constexpr HRESULT kDDERR_NOCOLORKEY = MakeDDHResult(215);
constexpr HRESULT kDDERR_NOEXCLUSIVEMODE = MakeDDHResult(225);
constexpr HRESULT kDDERR_NOTFOUND = MakeDDHResult(255);
constexpr HRESULT kDDERR_SURFACEALREADYATTACHED = MakeDDHResult(410);
constexpr HRESULT kDDERR_SURFACEBUSY = MakeDDHResult(430);
constexpr HRESULT kDDERR_SURFACELOST = MakeDDHResult(450);
constexpr HRESULT kDDERR_SURFACENOTATTACHED = MakeDDHResult(460);
constexpr HRESULT kDDERR_WASSTILLDRAWING = MakeDDHResult(540);
constexpr HRESULT kDDERR_CLIPPERISUSINGHWND = MakeDDHResult(567);
constexpr HRESULT kDDERR_NOCLIPPERATTACHED = MakeDDHResult(568);
constexpr HRESULT kDDERR_HWNDSUBCLASSED = MakeDDHResult(570);
constexpr HRESULT kDDERR_HWNDALREADYSET = MakeDDHResult(571);
constexpr HRESULT kDDERR_EXCLUSIVEMODEALREADYSET = MakeDDHResult(581);
constexpr HRESULT kDDERR_NOTFLIPPABLE = MakeDDHResult(582);
constexpr HRESULT kDDERR_NOTLOCKED = MakeDDHResult(584);
constexpr HRESULT kDDERR_NODC = MakeDDHResult(586);
constexpr HRESULT kDDERR_IMPLICITLYCREATED = MakeDDHResult(588);
constexpr HRESULT kDDERR_DCALREADYCREATED = MakeDDHResult(620);
constexpr HRESULT kDDERR_NOTPAGELOCKED = MakeDDHResult(680);
constexpr HRESULT kDDERR_MOREDATA = MakeDDHResult(690);

// Direct3D 7 HRESULTs (same DirectDraw facility 0x876).
constexpr HRESULT kD3DERR_BADMAJORVERSION = MakeDDHResult(700);
constexpr HRESULT kD3DERR_BADMINORVERSION = MakeDDHResult(701);
constexpr HRESULT kD3DERR_INVALID_DEVICE = MakeDDHResult(705);
constexpr HRESULT kD3DERR_INITFAILED = MakeDDHResult(706);
constexpr HRESULT kD3DERR_INVALIDCURRENTVIEWPORT = MakeDDHResult(735);
constexpr HRESULT kD3DERR_INVALIDPRIMITIVETYPE = MakeDDHResult(736);
constexpr HRESULT kD3DERR_INVALIDVERTEXTYPE = MakeDDHResult(737);
constexpr HRESULT kD3DERR_ZBUFF_NEEDS_SYSTEMMEMORY = MakeDDHResult(745);
constexpr HRESULT kD3DERR_ZBUFF_NEEDS_VIDEOMEMORY = MakeDDHResult(746);
constexpr HRESULT kD3DERR_INBEGIN = MakeDDHResult(770);
constexpr HRESULT kD3DERR_NOTINBEGIN = MakeDDHResult(771);
constexpr HRESULT kD3DERR_VERTEXBUFFEROPTIMIZED = MakeDDHResult(2060);
constexpr HRESULT kD3DERR_VBUFCREATEFAILED = MakeDDHResult(2061);
constexpr HRESULT kD3DERR_VERTEXBUFFERLOCKED = MakeDDHResult(2062);
constexpr HRESULT kD3DERR_VERTEXBUFFERUNLOCKFAILED = MakeDDHResult(2063);
constexpr HRESULT kD3DERR_UNSUPPORTEDCOLOROPERATION = MakeDDHResult(2073);
constexpr HRESULT kD3DERR_UNSUPPORTEDCOLORARG = MakeDDHResult(2074);
constexpr HRESULT kD3DERR_UNSUPPORTEDALPHAOPERATION = MakeDDHResult(2075);
constexpr HRESULT kD3DERR_UNSUPPORTEDALPHAARG = MakeDDHResult(2076);
constexpr HRESULT kD3DERR_TOOMANYOPERATIONS = MakeDDHResult(2077);
constexpr HRESULT kD3DERR_CONFLICTINGTEXTUREFILTER = MakeDDHResult(2078);
constexpr HRESULT kD3DERR_INVALIDMATRIX = MakeDDHResult(2084);
constexpr HRESULT kD3DERR_INVALIDSTATEBLOCK = MakeDDHResult(2100);
constexpr HRESULT kD3DERR_INBEGINSTATEBLOCK = MakeDDHResult(2101);
constexpr HRESULT kD3DERR_NOTINBEGINSTATEBLOCK = MakeDDHResult(2102);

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
constexpr DWORD kDDSCAPS2_HARDWAREDEINTERLACE = 0x00000000u;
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
constexpr DWORD kDDCAPS_BLTDEPTHFILL = 0x10000000u;
constexpr DWORD kDDCAPS_BLTSTRETCH = 0x00000200u;
constexpr DWORD kDDCAPS_COLORKEY = 0x00400000u;
constexpr DWORD kDDCAPS_GDI = 0x00000400u;
constexpr DWORD kDDCAPS_PALETTE = 0x00008000u;
constexpr DWORD kDDCAPS_ZBLTS = 0x00100000u;
constexpr DWORD kDDCAPS_CANBLTSYSMEM = 0x80000000u;

constexpr DWORD kDDCAPS2_CERTIFIED = 0x00000001u;
constexpr DWORD kDDCAPS2_NONLOCALVIDMEM = 0x00000200u;
constexpr DWORD kDDCAPS2_WIDESURFACES = 0x00001000u;
constexpr DWORD kDDCAPS2_COPYFOURCC = 0x00008000u;
constexpr DWORD kDDCAPS2_CANRENDERWINDOWED = 0x00080000u;

constexpr DWORD kDDCKEYCAPS_DESTBLT = 0x00000001u;
constexpr DWORD kDDCKEYCAPS_SRCBLT = 0x00000200u;

constexpr DWORD kDDFXCAPS_BLTALPHA = 0x00000001u;
constexpr DWORD kDDFXCAPS_BLTMIRRORLEFTRIGHT = 0x00000040u;
constexpr DWORD kDDFXCAPS_BLTMIRRORUPDOWN = 0x00000080u;
constexpr DWORD kDDFXCAPS_BLTSHRINKX = 0x00000400u;
constexpr DWORD kDDFXCAPS_BLTSHRINKY = 0x00001000u;
constexpr DWORD kDDFXCAPS_BLTSTRETCHX = 0x00004000u;
constexpr DWORD kDDFXCAPS_BLTSTRETCHY = 0x00010000u;

// Bit depth bitmask flags
constexpr DWORD kDDBD_8 = 0x00000800u;
constexpr DWORD kDDBD_16 = 0x00000400u;
constexpr DWORD kDDBD_24 = 0x00000200u;
constexpr DWORD kDDBD_32 = 0x00000100u;

// ColorKey, Blt, Flip, Lock flags
constexpr DWORD kDDCKEY_COLORSPACE = 0x00000001u;
constexpr DWORD kDDCKEY_DESTBLT = 0x00000002u;
constexpr DWORD kDDCKEY_DESTOVERLAY = 0x00000004u;
constexpr DWORD kDDCKEY_SRCBLT = 0x00000008u;
constexpr DWORD kDDCKEY_SRCOVERLAY = 0x00000010u;

constexpr DWORD kDDBLT_ASYNC = 0x00000200u;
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

// ---------------------------------------------------------------------------
// Direct3D 7 Constants, Render States, Texture Stages, FVF & Caps
// ---------------------------------------------------------------------------

// Clear flags
constexpr DWORD kD3DCLEAR_TARGET = 0x00000001u;
constexpr DWORD kD3DCLEAR_ZBUFFER = 0x00000002u;
constexpr DWORD kD3DCLEAR_STENCIL = 0x00000004u;

// D3DRENDERSTATETYPE
constexpr DWORD kD3DRENDERSTATE_ANTIALIAS = 2u;
constexpr DWORD kD3DRENDERSTATE_TEXTUREPERSPECTIVE = 4u;
constexpr DWORD kD3DRENDERSTATE_ZENABLE = 7u;
constexpr DWORD kD3DRENDERSTATE_FILLMODE = 8u;
constexpr DWORD kD3DRENDERSTATE_SHADEMODE = 9u;
constexpr DWORD kD3DRENDERSTATE_ZWRITEENABLE = 14u;
constexpr DWORD kD3DRENDERSTATE_ALPHATESTENABLE = 15u;
constexpr DWORD kD3DRENDERSTATE_LASTPIXEL = 16u;
constexpr DWORD kD3DRENDERSTATE_SRCBLEND = 19u;
constexpr DWORD kD3DRENDERSTATE_DESTBLEND = 20u;
constexpr DWORD kD3DRENDERSTATE_CULLMODE = 22u;
constexpr DWORD kD3DRENDERSTATE_ZFUNC = 23u;
constexpr DWORD kD3DRENDERSTATE_ALPHAREF = 24u;
constexpr DWORD kD3DRENDERSTATE_ALPHAFUNC = 25u;
constexpr DWORD kD3DRENDERSTATE_DITHERENABLE = 26u;
constexpr DWORD kD3DRENDERSTATE_ALPHABLENDENABLE = 27u;
constexpr DWORD kD3DRENDERSTATE_FOGENABLE = 28u;
constexpr DWORD kD3DRENDERSTATE_SPECULARENABLE = 29u;
constexpr DWORD kD3DRENDERSTATE_FOGCOLOR = 34u;
constexpr DWORD kD3DRENDERSTATE_FOGTABLEMODE = 35u;
constexpr DWORD kD3DRENDERSTATE_FOGSTART = 36u;
constexpr DWORD kD3DRENDERSTATE_FOGEND = 37u;
constexpr DWORD kD3DRENDERSTATE_FOGDENSITY = 38u;
constexpr DWORD kD3DRENDERSTATE_COLORKEYENABLE = 41u;
constexpr DWORD kD3DRENDERSTATE_ZBIAS = 47u;
constexpr DWORD kD3DRENDERSTATE_RANGEFOGENABLE = 48u;
constexpr DWORD kD3DRENDERSTATE_STENCILENABLE = 52u;
constexpr DWORD kD3DRENDERSTATE_TEXTUREFACTOR = 60u;
constexpr DWORD kD3DRENDERSTATE_CLIPPING = 136u;
constexpr DWORD kD3DRENDERSTATE_LIGHTING = 137u;
constexpr DWORD kD3DRENDERSTATE_EXTENTS = 138u;
constexpr DWORD kD3DRENDERSTATE_AMBIENT = 139u;
constexpr DWORD kD3DRENDERSTATE_FOGVERTEXMODE = 140u;
constexpr DWORD kD3DRENDERSTATE_COLORVERTEX = 141u;
constexpr DWORD kD3DRENDERSTATE_LOCALVIEWER = 142u;
constexpr DWORD kD3DRENDERSTATE_NORMALIZENORMALS = 143u;
constexpr DWORD kD3DRENDERSTATE_DIFFUSEMATERIALSOURCE = 145u;
constexpr DWORD kD3DRENDERSTATE_SPECULARMATERIALSOURCE = 146u;
constexpr DWORD kD3DRENDERSTATE_AMBIENTMATERIALSOURCE = 147u;
constexpr DWORD kD3DRENDERSTATE_EMISSIVEMATERIALSOURCE = 148u;

// Render state value enums
constexpr DWORD kD3DZB_FALSE = 0u;
constexpr DWORD kD3DZB_TRUE = 1u;
constexpr DWORD kD3DZB_USEW = 2u;

constexpr DWORD kD3DFILL_POINT = 1u;
constexpr DWORD kD3DFILL_WIREFRAME = 2u;
constexpr DWORD kD3DFILL_SOLID = 3u;

constexpr DWORD kD3DSHADE_FLAT = 1u;
constexpr DWORD kD3DSHADE_GOURAUD = 2u;
constexpr DWORD kD3DSHADE_PHONG = 3u;

constexpr DWORD kD3DCULL_NONE = 1u;
constexpr DWORD kD3DCULL_CW = 2u;
constexpr DWORD kD3DCULL_CCW = 3u;

constexpr DWORD kD3DFOG_NONE = 0u;
constexpr DWORD kD3DFOG_EXP = 1u;
constexpr DWORD kD3DFOG_EXP2 = 2u;
constexpr DWORD kD3DFOG_LINEAR = 3u;

constexpr DWORD kD3DMCS_MATERIAL = 0u;
constexpr DWORD kD3DMCS_COLOR1 = 1u;
constexpr DWORD kD3DMCS_COLOR2 = 2u;

// D3DTEXTURESTAGESTATETYPE
constexpr DWORD kD3DTSS_COLOROP = 1u;
constexpr DWORD kD3DTSS_COLORARG1 = 2u;
constexpr DWORD kD3DTSS_COLORARG2 = 3u;
constexpr DWORD kD3DTSS_ALPHAOP = 4u;
constexpr DWORD kD3DTSS_ALPHAARG1 = 5u;
constexpr DWORD kD3DTSS_ALPHAARG2 = 6u;
constexpr DWORD kD3DTSS_BUMPENVMAT00 = 7u;
constexpr DWORD kD3DTSS_BUMPENVMAT01 = 8u;
constexpr DWORD kD3DTSS_BUMPENVMAT10 = 9u;
constexpr DWORD kD3DTSS_BUMPENVMAT11 = 10u;
constexpr DWORD kD3DTSS_TEXCOORDINDEX = 11u;
constexpr DWORD kD3DTSS_ADDRESS = 12u;
constexpr DWORD kD3DTSS_ADDRESSU = 13u;
constexpr DWORD kD3DTSS_ADDRESSV = 14u;
constexpr DWORD kD3DTSS_BORDERCOLOR = 15u;
constexpr DWORD kD3DTSS_MAGFILTER = 16u;
constexpr DWORD kD3DTSS_MINFILTER = 17u;
constexpr DWORD kD3DTSS_MIPFILTER = 18u;
constexpr DWORD kD3DTSS_MIPMAPLODBIAS = 19u;
constexpr DWORD kD3DTSS_MAXMIPLEVEL = 20u;
constexpr DWORD kD3DTSS_MAXANISOTROPY = 21u;
constexpr DWORD kD3DTSS_TEXTURETRANSFORMFLAGS = 24u;

// D3DTRANSFORMSTATETYPE
constexpr DWORD kD3DTRANSFORMSTATE_WORLD = 1u;
constexpr DWORD kD3DTRANSFORMSTATE_VIEW = 2u;
constexpr DWORD kD3DTRANSFORMSTATE_PROJECTION = 3u;
constexpr DWORD kD3DTRANSFORMSTATE_WORLD1 = 4u;
constexpr DWORD kD3DTRANSFORMSTATE_WORLD2 = 5u;
constexpr DWORD kD3DTRANSFORMSTATE_WORLD3 = 6u;
constexpr DWORD kD3DTRANSFORMSTATE_TEXTURE0 = 16u;
constexpr DWORD kD3DTRANSFORMSTATE_TEXTURE1 = 17u;

// D3DFVF flexible vertex format flags
constexpr DWORD kD3DFVF_RESERVED0 = 0x0001u;
constexpr DWORD kD3DFVF_POSITION_MASK = 0x000Eu;
constexpr DWORD kD3DFVF_XYZ = 0x0002u;
constexpr DWORD kD3DFVF_XYZRHW = 0x0004u;
constexpr DWORD kD3DFVF_XYZB1 = 0x0006u;
constexpr DWORD kD3DFVF_XYZB2 = 0x0008u;
constexpr DWORD kD3DFVF_XYZB3 = 0x000Au;
constexpr DWORD kD3DFVF_XYZB4 = 0x000Cu;
constexpr DWORD kD3DFVF_XYZB5 = 0x000Eu;
constexpr DWORD kD3DFVF_NORMAL = 0x0010u;
constexpr DWORD kD3DFVF_RESERVED1 = 0x0020u;
constexpr DWORD kD3DFVF_DIFFUSE = 0x0040u;
constexpr DWORD kD3DFVF_SPECULAR = 0x0080u;
constexpr DWORD kD3DFVF_TEXCOUNT_MASK = 0x0F00u;
constexpr DWORD kD3DFVF_TEXCOUNT_SHIFT = 8u;
constexpr DWORD kD3DFVF_TEX0 = 0x0000u;
constexpr DWORD kD3DFVF_TEX1 = 0x0100u;
constexpr DWORD kD3DFVF_TEX2 = 0x0200u;
constexpr DWORD kD3DFVF_TEX3 = 0x0300u;
constexpr DWORD kD3DFVF_TEX4 = 0x0400u;
constexpr DWORD kD3DFVF_TEX5 = 0x0500u;
constexpr DWORD kD3DFVF_TEX6 = 0x0600u;
constexpr DWORD kD3DFVF_TEX7 = 0x0700u;
constexpr DWORD kD3DFVF_TEX8 = 0x0800u;

// D3DVOP ProcessVertices vertex operation flags
constexpr DWORD kD3DVOP_TRANSFORM = 0x00000001u;
constexpr DWORD kD3DVOP_CLIP = 0x00000004u;
constexpr DWORD kD3DVOP_EXTENTS = 0x00000008u;
constexpr DWORD kD3DVOP_LIGHT = 0x00000400u;
constexpr DWORD kD3DPV_DONOTCOPYDATA = 0x00000001u;

// D3DPRIMITIVETYPE
constexpr DWORD kD3DPT_POINTLIST = 1u;
constexpr DWORD kD3DPT_LINELIST = 2u;
constexpr DWORD kD3DPT_LINESTRIP = 3u;
constexpr DWORD kD3DPT_TRIANGLELIST = 4u;
constexpr DWORD kD3DPT_TRIANGLESTRIP = 5u;
constexpr DWORD kD3DPT_TRIANGLEFAN = 6u;

// D3DTEXTUREOP
constexpr DWORD kD3DTOP_DISABLE = 1u;
constexpr DWORD kD3DTOP_SELECTARG1 = 2u;
constexpr DWORD kD3DTOP_SELECTARG2 = 3u;
constexpr DWORD kD3DTOP_MODULATE = 4u;
constexpr DWORD kD3DTOP_MODULATE2X = 5u;
constexpr DWORD kD3DTOP_MODULATE4X = 6u;
constexpr DWORD kD3DTOP_ADD = 7u;
constexpr DWORD kD3DTOP_ADDSIGNED = 8u;
constexpr DWORD kD3DTOP_ADDSIGNED2X = 9u;
constexpr DWORD kD3DTOP_SUBTRACT = 10u;
constexpr DWORD kD3DTOP_ADDSMOOTH = 11u;
constexpr DWORD kD3DTOP_BLENDDIFFUSEALPHA = 12u;
constexpr DWORD kD3DTOP_BLENDTEXTUREALPHA = 13u;
constexpr DWORD kD3DTOP_BLENDFACTORALPHA = 14u;
constexpr DWORD kD3DTOP_BLENDTEXTUREALPHAPM = 15u;
constexpr DWORD kD3DTOP_BLENDCURRENTALPHA = 16u;
constexpr DWORD kD3DTOP_PREMODULATE = 17u;
constexpr DWORD kD3DTOP_MODULATEALPHA_ADDCOLOR = 18u;
constexpr DWORD kD3DTOP_MODULATECOLOR_ADDALPHA = 19u;
constexpr DWORD kD3DTOP_MODULATEINVALPHA_ADDCOLOR = 20u;
constexpr DWORD kD3DTOP_MODULATEINVCOLOR_ADDALPHA = 21u;
constexpr DWORD kD3DTOP_BUMPENVMAP = 22u;
constexpr DWORD kD3DTOP_BUMPENVMAPLUMINANCE = 23u;
constexpr DWORD kD3DTOP_DOTPRODUCT3 = 24u;

// D3DTA texture argument flags
constexpr DWORD kD3DTA_SELECTMASK = 0x0000000Fu;
constexpr DWORD kD3DTA_DIFFUSE = 0x00000000u;
constexpr DWORD kD3DTA_CURRENT = 0x00000001u;
constexpr DWORD kD3DTA_TEXTURE = 0x00000002u;
constexpr DWORD kD3DTA_TFACTOR = 0x00000003u;
constexpr DWORD kD3DTA_SPECULAR = 0x00000004u;
constexpr DWORD kD3DTA_COMPLEMENT = 0x00000010u;
constexpr DWORD kD3DTA_ALPHAREPLICATE = 0x00000020u;

// D3DBLEND
constexpr DWORD kD3DBLEND_ZERO = 1u;
constexpr DWORD kD3DBLEND_ONE = 2u;
constexpr DWORD kD3DBLEND_SRCCOLOR = 3u;
constexpr DWORD kD3DBLEND_INVSRCCOLOR = 4u;
constexpr DWORD kD3DBLEND_SRCALPHA = 5u;
constexpr DWORD kD3DBLEND_INVSRCALPHA = 6u;
constexpr DWORD kD3DBLEND_DESTALPHA = 7u;
constexpr DWORD kD3DBLEND_INVDESTALPHA = 8u;
constexpr DWORD kD3DBLEND_DESTCOLOR = 9u;
constexpr DWORD kD3DBLEND_INVDESTCOLOR = 10u;
constexpr DWORD kD3DBLEND_SRCALPHASAT = 11u;
constexpr DWORD kD3DBLEND_BOTHSRCALPHA = 12u;
constexpr DWORD kD3DBLEND_BOTHINVSRCALPHA = 13u;

// D3DCMPFUNC
constexpr DWORD kD3DCMP_NEVER = 1u;
constexpr DWORD kD3DCMP_LESS = 2u;
constexpr DWORD kD3DCMP_EQUAL = 3u;
constexpr DWORD kD3DCMP_LESSEQUAL = 4u;
constexpr DWORD kD3DCMP_GREATER = 5u;
constexpr DWORD kD3DCMP_NOTEQUAL = 6u;
constexpr DWORD kD3DCMP_GREATEREQUAL = 7u;
constexpr DWORD kD3DCMP_ALWAYS = 8u;

// Texture filters: DX7 D3DTFG (mag), D3DTFN (min), D3DTFP (mip), plus D3DTEXF aliases.
constexpr DWORD kD3DTFG_POINT = 1u;
constexpr DWORD kD3DTFG_LINEAR = 2u;
constexpr DWORD kD3DTFG_FLATCUBIC = 3u;
constexpr DWORD kD3DTFG_GAUSSIANCUBIC = 4u;
constexpr DWORD kD3DTFG_ANISOTROPIC = 5u;

constexpr DWORD kD3DTFN_POINT = 1u;
constexpr DWORD kD3DTFN_LINEAR = 2u;
constexpr DWORD kD3DTFN_ANISOTROPIC = 3u;

constexpr DWORD kD3DTFP_NONE = 1u;
constexpr DWORD kD3DTFP_POINT = 2u;
constexpr DWORD kD3DTFP_LINEAR = 3u;

constexpr DWORD kD3DTEXF_NONE = 0u;
constexpr DWORD kD3DTEXF_POINT = 1u;
constexpr DWORD kD3DTEXF_LINEAR = 2u;
constexpr DWORD kD3DTEXF_ANISOTROPIC = 3u;

// D3DTEXTUREADDRESS
constexpr DWORD kD3DTADDRESS_WRAP = 1u;
constexpr DWORD kD3DTADDRESS_MIRROR = 2u;
constexpr DWORD kD3DTADDRESS_CLAMP = 3u;
constexpr DWORD kD3DTADDRESS_BORDER = 4u;

// D3DLIGHTTYPE
constexpr DWORD kD3DLIGHT_POINT = 1u;
constexpr DWORD kD3DLIGHT_SPOT = 2u;
constexpr DWORD kD3DLIGHT_DIRECTIONAL = 3u;

// D3DSTATEBLOCKTYPE
constexpr DWORD kD3DSBT_ALL = 1u;
constexpr DWORD kD3DSBT_PIXELSTATE = 2u;
constexpr DWORD kD3DSBT_VERTEXSTATE = 3u;

// D3DVBCAPS
constexpr DWORD kD3DVBCAPS_DONOTCLIP = 0x00000001u;
constexpr DWORD kD3DVBCAPS_SYSTEMMEMORY = 0x00000800u;
constexpr DWORD kD3DVBCAPS_WRITEONLY = 0x00010000u;
constexpr DWORD kD3DVBCAPS_OPTIMIZED = 0x80000000u;

// D3DDEVICEDESC7 / D3DPRIMCAPS capability flags
constexpr DWORD kD3DDEVCAPS_FLOATTLVERTEX = 0x00000001u;
constexpr DWORD kD3DDEVCAPS_SORTINCREASINGZ = 0x00000002u;
constexpr DWORD kD3DDEVCAPS_SORTDECREASINGZ = 0x00000004u;
constexpr DWORD kD3DDEVCAPS_SORTEXACT = 0x00000008u;
constexpr DWORD kD3DDEVCAPS_EXECUTESYSTEMMEMORY = 0x00000010u;
constexpr DWORD kD3DDEVCAPS_EXECUTEVIDEOMEMORY = 0x00000020u;
constexpr DWORD kD3DDEVCAPS_TLVERTEXSYSTEMMEMORY = 0x00000040u;
constexpr DWORD kD3DDEVCAPS_TLVERTEXVIDEOMEMORY = 0x00000080u;
constexpr DWORD kD3DDEVCAPS_TEXTURESYSTEMMEMORY = 0x00000100u;
constexpr DWORD kD3DDEVCAPS_TEXTUREVIDEOMEMORY = 0x00000200u;
constexpr DWORD kD3DDEVCAPS_DRAWPRIMTLVERTEX = 0x00000400u;
constexpr DWORD kD3DDEVCAPS_CANRENDERAFTERFLIP = 0x00000800u;
constexpr DWORD kD3DDEVCAPS_TEXTURENONLOCALVIDMEM = 0x00001000u;
constexpr DWORD kD3DDEVCAPS_DRAWPRIMITIVES2 = 0x00002000u;
constexpr DWORD kD3DDEVCAPS_SEPARATETEXTUREMEMORIES = 0x00004000u;
constexpr DWORD kD3DDEVCAPS_DRAWPRIMITIVES2EX = 0x00008000u;
constexpr DWORD kD3DDEVCAPS_HWTRANSFORMANDLIGHT = 0x00010000u;
constexpr DWORD kD3DDEVCAPS_CANBLTSYSTONONLOCAL = 0x00020000u;
constexpr DWORD kD3DDEVCAPS_HWRASTERIZATION = 0x00080000u;

constexpr DWORD kD3DPMISCCAPS_MASKZ = 0x00000002u;
constexpr DWORD kD3DPMISCCAPS_CULLNONE = 0x00000010u;
constexpr DWORD kD3DPMISCCAPS_CULLCW = 0x00000020u;
constexpr DWORD kD3DPMISCCAPS_CULLCCW = 0x00000040u;

constexpr DWORD kD3DPRASTERCAPS_DITHER = 0x00000001u;
constexpr DWORD kD3DPRASTERCAPS_ZTEST = 0x00000010u;
constexpr DWORD kD3DPRASTERCAPS_FOGVERTEX = 0x00000080u;
constexpr DWORD kD3DPRASTERCAPS_FOGTABLE = 0x00000100u;
constexpr DWORD kD3DPRASTERCAPS_MIPMAPLODBIAS = 0x00002000u;
constexpr DWORD kD3DPRASTERCAPS_ZBIAS = 0x00004000u;
constexpr DWORD kD3DPRASTERCAPS_ANISOTROPY = 0x00020000u;
constexpr DWORD kD3DPRASTERCAPS_WFOG = 0x00100000u;
constexpr DWORD kD3DPRASTERCAPS_ZFOG = 0x00200000u;

constexpr DWORD kD3DPCMPCAPS_NEVER = 0x00000001u;
constexpr DWORD kD3DPCMPCAPS_LESS = 0x00000002u;
constexpr DWORD kD3DPCMPCAPS_EQUAL = 0x00000004u;
constexpr DWORD kD3DPCMPCAPS_LESSEQUAL = 0x00000008u;
constexpr DWORD kD3DPCMPCAPS_GREATER = 0x00000010u;
constexpr DWORD kD3DPCMPCAPS_NOTEQUAL = 0x00000020u;
constexpr DWORD kD3DPCMPCAPS_GREATEREQUAL = 0x00000040u;
constexpr DWORD kD3DPCMPCAPS_ALWAYS = 0x00000080u;

constexpr DWORD kD3DPBLENDCAPS_ZERO = 0x00000001u;
constexpr DWORD kD3DPBLENDCAPS_ONE = 0x00000002u;
constexpr DWORD kD3DPBLENDCAPS_SRCCOLOR = 0x00000004u;
constexpr DWORD kD3DPBLENDCAPS_INVSRCCOLOR = 0x00000008u;
constexpr DWORD kD3DPBLENDCAPS_SRCALPHA = 0x00000010u;
constexpr DWORD kD3DPBLENDCAPS_INVSRCALPHA = 0x00000020u;
constexpr DWORD kD3DPBLENDCAPS_DESTALPHA = 0x00000040u;
constexpr DWORD kD3DPBLENDCAPS_INVDESTALPHA = 0x00000080u;
constexpr DWORD kD3DPBLENDCAPS_DESTCOLOR = 0x00000100u;
constexpr DWORD kD3DPBLENDCAPS_INVDESTCOLOR = 0x00000200u;
constexpr DWORD kD3DPBLENDCAPS_SRCALPHASAT = 0x00000400u;
constexpr DWORD kD3DPBLENDCAPS_BOTHSRCALPHA = 0x00000800u;
constexpr DWORD kD3DPBLENDCAPS_BOTHINVSRCALPHA = 0x00001000u;

constexpr DWORD kD3DPSHADECAPS_COLORFLATRGB = 0x00000002u;
constexpr DWORD kD3DPSHADECAPS_COLORGOURAUDRGB = 0x00000008u;
constexpr DWORD kD3DPSHADECAPS_SPECULARFLATRGB = 0x00000080u;
constexpr DWORD kD3DPSHADECAPS_SPECULARGOURAUDRGB = 0x00000200u;
constexpr DWORD kD3DPSHADECAPS_ALPHAFLATBLEND = 0x00001000u;
constexpr DWORD kD3DPSHADECAPS_ALPHAGOURAUDBLEND = 0x00004000u;
constexpr DWORD kD3DPSHADECAPS_FOGFLAT = 0x00040000u;
constexpr DWORD kD3DPSHADECAPS_FOGGOURAUD = 0x00080000u;

constexpr DWORD kD3DPTEXTURECAPS_PERSPECTIVE = 0x00000001u;
constexpr DWORD kD3DPTEXTURECAPS_ALPHA = 0x00000004u;
constexpr DWORD kD3DPTEXTURECAPS_TRANSPARENCY = 0x00000008u;
constexpr DWORD kD3DPTEXTURECAPS_BORDER = 0x00000010u;
constexpr DWORD kD3DPTEXTURECAPS_TEXREPEATNOTSCALEDBYSIZE = 0x00000040u;
constexpr DWORD kD3DPTEXTURECAPS_ALPHAPALETTE = 0x00000080u;
constexpr DWORD kD3DPTEXTURECAPS_NONPOW2CONDITIONAL = 0x00000100u;
constexpr DWORD kD3DPTEXTURECAPS_PROJECTED = 0x00000400u;
constexpr DWORD kD3DPTEXTURECAPS_CUBEMAP = 0x00000800u;
constexpr DWORD kD3DPTEXTURECAPS_COLORKEYBLEND = 0x00001000u;

constexpr DWORD kD3DPTFILTERCAPS_NEAREST = 0x00000001u;
constexpr DWORD kD3DPTFILTERCAPS_LINEAR = 0x00000002u;
constexpr DWORD kD3DPTFILTERCAPS_MIPNEAREST = 0x00000004u;
constexpr DWORD kD3DPTFILTERCAPS_MIPLINEAR = 0x00000008u;
constexpr DWORD kD3DPTFILTERCAPS_LINEARMIPNEAREST = 0x00000010u;
constexpr DWORD kD3DPTFILTERCAPS_LINEARMIPLINEAR = 0x00000020u;
constexpr DWORD kD3DPTFILTERCAPS_MINFPOINT = 0x00000100u;
constexpr DWORD kD3DPTFILTERCAPS_MINFLINEAR = 0x00000200u;
constexpr DWORD kD3DPTFILTERCAPS_MINFANISOTROPIC = 0x00000400u;
constexpr DWORD kD3DPTFILTERCAPS_MIPFPOINT = 0x00010000u;
constexpr DWORD kD3DPTFILTERCAPS_MIPFLINEAR = 0x00020000u;
constexpr DWORD kD3DPTFILTERCAPS_MAGFPOINT = 0x01000000u;
constexpr DWORD kD3DPTFILTERCAPS_MAGFLINEAR = 0x02000000u;
constexpr DWORD kD3DPTFILTERCAPS_MAGFANISOTROPIC = 0x04000000u;

constexpr DWORD kD3DPTBLENDCAPS_DECAL = 0x00000001u;
constexpr DWORD kD3DPTBLENDCAPS_MODULATE = 0x00000002u;
constexpr DWORD kD3DPTBLENDCAPS_DECALALPHA = 0x00000004u;
constexpr DWORD kD3DPTBLENDCAPS_MODULATEALPHA = 0x00000008u;
constexpr DWORD kD3DPTBLENDCAPS_COPY = 0x00000040u;
constexpr DWORD kD3DPTBLENDCAPS_ADD = 0x00000080u;

constexpr DWORD kD3DPTADDRESSCAPS_WRAP = 0x00000001u;
constexpr DWORD kD3DPTADDRESSCAPS_MIRROR = 0x00000002u;
constexpr DWORD kD3DPTADDRESSCAPS_CLAMP = 0x00000004u;
constexpr DWORD kD3DPTADDRESSCAPS_BORDER = 0x00000008u;
constexpr DWORD kD3DPTADDRESSCAPS_INDEPENDENTUV = 0x00000010u;

constexpr DWORD kD3DTEXOPCAPS_DISABLE = 0x00000001u;
constexpr DWORD kD3DTEXOPCAPS_SELECTARG1 = 0x00000002u;
constexpr DWORD kD3DTEXOPCAPS_SELECTARG2 = 0x00000004u;
constexpr DWORD kD3DTEXOPCAPS_MODULATE = 0x00000008u;
constexpr DWORD kD3DTEXOPCAPS_MODULATE2X = 0x00000010u;
constexpr DWORD kD3DTEXOPCAPS_MODULATE4X = 0x00000020u;
constexpr DWORD kD3DTEXOPCAPS_ADD = 0x00000040u;
constexpr DWORD kD3DTEXOPCAPS_ADDSIGNED = 0x00000080u;
constexpr DWORD kD3DTEXOPCAPS_ADDSIGNED2X = 0x00000100u;
constexpr DWORD kD3DTEXOPCAPS_SUBTRACT = 0x00000200u;
constexpr DWORD kD3DTEXOPCAPS_ADDSMOOTH = 0x00000400u;
constexpr DWORD kD3DTEXOPCAPS_BLENDDIFFUSEALPHA = 0x00000800u;
constexpr DWORD kD3DTEXOPCAPS_BLENDTEXTUREALPHA = 0x00001000u;
constexpr DWORD kD3DTEXOPCAPS_BLENDFACTORALPHA = 0x00002000u;
constexpr DWORD kD3DTEXOPCAPS_BLENDTEXTUREALPHAPM = 0x00004000u;
constexpr DWORD kD3DTEXOPCAPS_BLENDCURRENTALPHA = 0x00008000u;

constexpr DWORD kD3DVTXPCAPS_TEXGEN = 0x00000001u;
constexpr DWORD kD3DVTXPCAPS_MATERIALSOURCE7 = 0x00000002u;
constexpr DWORD kD3DVTXPCAPS_DIRECTIONALLIGHTS = 0x00000008u;
constexpr DWORD kD3DVTXPCAPS_POSITIONALLIGHTS = 0x00000010u;
constexpr DWORD kD3DVTXPCAPS_LOCALVIEWER = 0x00000020u;

constexpr DWORD kD3DFVFCAPS_TEXCOORDCOUNTMASK = 0x0000FFFFu;
constexpr DWORD kD3DFVFCAPS_DONOTSTRIPELEMENTS = 0x00080000u;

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
