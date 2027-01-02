#include "dx7/dx7_state.h"

#include "common/bw_logger.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bw::dx7 {

namespace {

constexpr DWORD kPixelRenderStates[] = {
    kD3DRENDERSTATE_ANTIALIAS,
    kD3DRENDERSTATE_TEXTUREPERSPECTIVE,
    kD3DRENDERSTATE_ZENABLE,
    kD3DRENDERSTATE_FILLMODE,
    kD3DRENDERSTATE_SHADEMODE,
    kD3DRENDERSTATE_ZWRITEENABLE,
    kD3DRENDERSTATE_ALPHATESTENABLE,
    kD3DRENDERSTATE_LASTPIXEL,
    kD3DRENDERSTATE_SRCBLEND,
    kD3DRENDERSTATE_DESTBLEND,
    kD3DRENDERSTATE_ZFUNC,
    kD3DRENDERSTATE_ALPHAREF,
    kD3DRENDERSTATE_ALPHAFUNC,
    kD3DRENDERSTATE_DITHERENABLE,
    kD3DRENDERSTATE_ALPHABLENDENABLE,
    kD3DRENDERSTATE_FOGENABLE,
    kD3DRENDERSTATE_SPECULARENABLE,
    kD3DRENDERSTATE_FOGCOLOR,
    kD3DRENDERSTATE_FOGTABLEMODE,
    kD3DRENDERSTATE_FOGSTART,
    kD3DRENDERSTATE_FOGEND,
    kD3DRENDERSTATE_FOGDENSITY,
    kD3DRENDERSTATE_COLORKEYENABLE,
    kD3DRENDERSTATE_ZBIAS,
    kD3DRENDERSTATE_STENCILENABLE,
    kD3DRENDERSTATE_TEXTUREFACTOR,
};

constexpr DWORD kVertexRenderStates[] = {
    kD3DRENDERSTATE_SHADEMODE,
    kD3DRENDERSTATE_CULLMODE,
    kD3DRENDERSTATE_FOGENABLE,
    kD3DRENDERSTATE_SPECULARENABLE,
    kD3DRENDERSTATE_FOGSTART,
    kD3DRENDERSTATE_FOGEND,
    kD3DRENDERSTATE_FOGDENSITY,
    kD3DRENDERSTATE_RANGEFOGENABLE,
    kD3DRENDERSTATE_CLIPPING,
    kD3DRENDERSTATE_LIGHTING,
    kD3DRENDERSTATE_EXTENTS,
    kD3DRENDERSTATE_AMBIENT,
    kD3DRENDERSTATE_FOGVERTEXMODE,
    kD3DRENDERSTATE_COLORVERTEX,
    kD3DRENDERSTATE_LOCALVIEWER,
    kD3DRENDERSTATE_NORMALIZENORMALS,
    kD3DRENDERSTATE_DIFFUSEMATERIALSOURCE,
    kD3DRENDERSTATE_SPECULARMATERIALSOURCE,
    kD3DRENDERSTATE_AMBIENTMATERIALSOURCE,
    kD3DRENDERSTATE_EMISSIVEMATERIALSOURCE,
};

constexpr DWORD kPixelTssStates[] = {
    kD3DTSS_COLOROP,
    kD3DTSS_COLORARG1,
    kD3DTSS_COLORARG2,
    kD3DTSS_ALPHAOP,
    kD3DTSS_ALPHAARG1,
    kD3DTSS_ALPHAARG2,
    kD3DTSS_ADDRESSU,
    kD3DTSS_ADDRESSV,
    kD3DTSS_BORDERCOLOR,
    kD3DTSS_MAGFILTER,
    kD3DTSS_MINFILTER,
    kD3DTSS_MIPFILTER,
    kD3DTSS_MIPMAPLODBIAS,
    kD3DTSS_MAXMIPLEVEL,
    kD3DTSS_MAXANISOTROPY,
};

constexpr DWORD kVertexTssStates[] = {
    kD3DTSS_TEXCOORDINDEX,
    kD3DTSS_TEXTURETRANSFORMFLAGS,
};

constexpr DWORD kAllTrackedTransforms[] = {
    kD3DTRANSFORMSTATE_WORLD,
    kD3DTRANSFORMSTATE_VIEW,
    kD3DTRANSFORMSTATE_PROJECTION,
    kD3DTRANSFORMSTATE_TEXTURE0,
    kD3DTRANSFORMSTATE_TEXTURE1,
};

bool IsSupportedTextureOp(DWORD op) noexcept {
    switch (op) {
        case kD3DTOP_DISABLE:
        case kD3DTOP_SELECTARG1:
        case kD3DTOP_SELECTARG2:
        case kD3DTOP_MODULATE:
        case kD3DTOP_MODULATE2X:
        case kD3DTOP_MODULATE4X:
        case kD3DTOP_ADD:
        case kD3DTOP_ADDSIGNED:
        case kD3DTOP_ADDSIGNED2X:
        case kD3DTOP_SUBTRACT:
        case kD3DTOP_ADDSMOOTH:
        case kD3DTOP_BLENDDIFFUSEALPHA:
        case kD3DTOP_BLENDTEXTUREALPHA:
        case kD3DTOP_BLENDFACTORALPHA:
        case kD3DTOP_BLENDTEXTUREALPHAPM:
        case kD3DTOP_BLENDCURRENTALPHA:
            return true;
        default:
            return false;
    }
}

bool IsSupportedTextureArg(DWORD arg) noexcept {
    const DWORD sel = arg & kD3DTA_SELECTMASK;
    return sel <= kD3DTA_SPECULAR;
}

size_t Fnv1aBytes(const void* data, size_t len) noexcept {
    const auto* bytes = static_cast<const uint8_t*>(data);
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint32_t>(bytes[i]);
        h *= 16777619u;
    }
    return static_cast<size_t>(h);
}

D3D11_BLEND MapDx7BlendColor(DWORD blend) noexcept {
    switch (blend) {
        case kD3DBLEND_ZERO:            return D3D11_BLEND_ZERO;
        case kD3DBLEND_ONE:             return D3D11_BLEND_ONE;
        case kD3DBLEND_SRCCOLOR:        return D3D11_BLEND_SRC_COLOR;
        case kD3DBLEND_INVSRCCOLOR:     return D3D11_BLEND_INV_SRC_COLOR;
        case kD3DBLEND_SRCALPHA:        return D3D11_BLEND_SRC_ALPHA;
        case kD3DBLEND_INVSRCALPHA:     return D3D11_BLEND_INV_SRC_ALPHA;
        case kD3DBLEND_DESTALPHA:       return D3D11_BLEND_DEST_ALPHA;
        case kD3DBLEND_INVDESTALPHA:    return D3D11_BLEND_INV_DEST_ALPHA;
        case kD3DBLEND_DESTCOLOR:       return D3D11_BLEND_DEST_COLOR;
        case kD3DBLEND_INVDESTCOLOR:    return D3D11_BLEND_INV_DEST_COLOR;
        case kD3DBLEND_SRCALPHASAT:     return D3D11_BLEND_SRC_ALPHA_SAT;
        case kD3DBLEND_BOTHSRCALPHA:    return D3D11_BLEND_SRC_ALPHA;
        case kD3DBLEND_BOTHINVSRCALPHA: return D3D11_BLEND_INV_SRC_ALPHA;
        default:                        return D3D11_BLEND_ONE;
    }
}

// D3D11 forbids *_COLOR blend factors for SrcBlendAlpha/DestBlendAlpha.
D3D11_BLEND MapDx7BlendAlpha(DWORD blend) noexcept {
    switch (blend) {
        case kD3DBLEND_ZERO:            return D3D11_BLEND_ZERO;
        case kD3DBLEND_ONE:             return D3D11_BLEND_ONE;
        case kD3DBLEND_SRCCOLOR:        return D3D11_BLEND_SRC_ALPHA;
        case kD3DBLEND_INVSRCCOLOR:     return D3D11_BLEND_INV_SRC_ALPHA;
        case kD3DBLEND_SRCALPHA:        return D3D11_BLEND_SRC_ALPHA;
        case kD3DBLEND_INVSRCALPHA:     return D3D11_BLEND_INV_SRC_ALPHA;
        case kD3DBLEND_DESTALPHA:       return D3D11_BLEND_DEST_ALPHA;
        case kD3DBLEND_INVDESTALPHA:    return D3D11_BLEND_INV_DEST_ALPHA;
        case kD3DBLEND_DESTCOLOR:       return D3D11_BLEND_DEST_ALPHA;
        case kD3DBLEND_INVDESTCOLOR:    return D3D11_BLEND_INV_DEST_ALPHA;
        case kD3DBLEND_SRCALPHASAT:     return D3D11_BLEND_SRC_ALPHA_SAT;
        case kD3DBLEND_BOTHSRCALPHA:    return D3D11_BLEND_SRC_ALPHA;
        case kD3DBLEND_BOTHINVSRCALPHA: return D3D11_BLEND_INV_SRC_ALPHA;
        default:                        return D3D11_BLEND_ONE;
    }
}

D3D11_COMPARISON_FUNC MapDx7Comparison(DWORD cmp) noexcept {
    switch (cmp) {
        case kD3DCMP_NEVER:        return D3D11_COMPARISON_NEVER;
        case kD3DCMP_LESS:         return D3D11_COMPARISON_LESS;
        case kD3DCMP_EQUAL:        return D3D11_COMPARISON_EQUAL;
        case kD3DCMP_LESSEQUAL:    return D3D11_COMPARISON_LESS_EQUAL;
        case kD3DCMP_GREATER:      return D3D11_COMPARISON_GREATER;
        case kD3DCMP_NOTEQUAL:     return D3D11_COMPARISON_NOT_EQUAL;
        case kD3DCMP_GREATEREQUAL: return D3D11_COMPARISON_GREATER_EQUAL;
        case kD3DCMP_ALWAYS:       return D3D11_COMPARISON_ALWAYS;
        default:                   return D3D11_COMPARISON_LESS_EQUAL;
    }
}

D3D11_TEXTURE_ADDRESS_MODE MapDx7Address(DWORD addr) noexcept {
    switch (addr) {
        case kD3DTADDRESS_WRAP:   return D3D11_TEXTURE_ADDRESS_WRAP;
        case kD3DTADDRESS_MIRROR: return D3D11_TEXTURE_ADDRESS_MIRROR;
        case kD3DTADDRESS_CLAMP:  return D3D11_TEXTURE_ADDRESS_CLAMP;
        case kD3DTADDRESS_BORDER: return D3D11_TEXTURE_ADDRESS_BORDER;
        default:                  return D3D11_TEXTURE_ADDRESS_WRAP;
    }
}

template <typename MapT>
void ReleaseComMap(MapT& map) noexcept {
    for (auto& kv : map) {
        if (kv.second) {
            kv.second->Release();
        }
    }
    map.clear();
}

} // namespace

// ---------------------------------------------------------------------------
// Matrix & Bit Conversion Helpers
// ---------------------------------------------------------------------------

D3DMATRIX MakeIdentityD3DMatrix() noexcept {
    D3DMATRIX m{};
    m.m[0][0] = 1.0f;
    m.m[1][1] = 1.0f;
    m.m[2][2] = 1.0f;
    m.m[3][3] = 1.0f;
    return m;
}

D3DMATRIX MultiplyD3DMatrix(const D3DMATRIX& lhs, const D3DMATRIX& rhs) noexcept {
    D3DMATRIX out{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            out.m[r][c] =
                lhs.m[r][0] * rhs.m[0][c] +
                lhs.m[r][1] * rhs.m[1][c] +
                lhs.m[r][2] * rhs.m[2][c] +
                lhs.m[r][3] * rhs.m[3][c];
        }
    }
    return out;
}

DWORD FloatToDwordBits(float v) noexcept {
    DWORD bits = 0u;
    std::memcpy(&bits, &v, sizeof(DWORD));
    return bits;
}

float DwordBitsToFloat(DWORD bits) noexcept {
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(float));
    return v;
}

// ---------------------------------------------------------------------------
// FfpState Defaults & Live State Operations
// ---------------------------------------------------------------------------

FfpState MakeDefaultFfpState(
    uint32_t viewportWidth,
    uint32_t viewportHeight,
    bool hasZBuffer
) noexcept {
    FfpState state{};
    std::memset(&state, 0, sizeof(state));

    // Direct3D 7 specification defaults for render states.
    state.renderStates[kD3DRENDERSTATE_ANTIALIAS] = 0u;
    state.renderStates[kD3DRENDERSTATE_TEXTUREPERSPECTIVE] = TRUE;
    state.renderStates[kD3DRENDERSTATE_ZENABLE] = hasZBuffer ? kD3DZB_TRUE : kD3DZB_FALSE;
    state.renderStates[kD3DRENDERSTATE_FILLMODE] = kD3DFILL_SOLID;
    state.renderStates[kD3DRENDERSTATE_SHADEMODE] = kD3DSHADE_GOURAUD;
    state.renderStates[kD3DRENDERSTATE_ZWRITEENABLE] = TRUE;
    state.renderStates[kD3DRENDERSTATE_ALPHATESTENABLE] = FALSE;
    state.renderStates[kD3DRENDERSTATE_LASTPIXEL] = TRUE;
    state.renderStates[kD3DRENDERSTATE_SRCBLEND] = kD3DBLEND_ONE;
    state.renderStates[kD3DRENDERSTATE_DESTBLEND] = kD3DBLEND_ZERO;
    state.renderStates[kD3DRENDERSTATE_CULLMODE] = kD3DCULL_CCW;
    state.renderStates[kD3DRENDERSTATE_ZFUNC] = kD3DCMP_LESSEQUAL;
    state.renderStates[kD3DRENDERSTATE_ALPHAREF] = 0u;
    state.renderStates[kD3DRENDERSTATE_ALPHAFUNC] = kD3DCMP_ALWAYS;
    state.renderStates[kD3DRENDERSTATE_DITHERENABLE] = FALSE;
    state.renderStates[kD3DRENDERSTATE_ALPHABLENDENABLE] = FALSE;
    state.renderStates[kD3DRENDERSTATE_FOGENABLE] = FALSE;
    state.renderStates[kD3DRENDERSTATE_SPECULARENABLE] = FALSE;
    state.renderStates[kD3DRENDERSTATE_FOGCOLOR] = 0x00000000u;
    state.renderStates[kD3DRENDERSTATE_FOGTABLEMODE] = kD3DFOG_NONE;
    state.renderStates[kD3DRENDERSTATE_FOGSTART] = FloatToDwordBits(0.0f);
    state.renderStates[kD3DRENDERSTATE_FOGEND] = FloatToDwordBits(1.0f);
    state.renderStates[kD3DRENDERSTATE_FOGDENSITY] = FloatToDwordBits(1.0f);
    state.renderStates[kD3DRENDERSTATE_COLORKEYENABLE] = FALSE;
    state.renderStates[kD3DRENDERSTATE_ZBIAS] = 0u;
    state.renderStates[kD3DRENDERSTATE_RANGEFOGENABLE] = FALSE;
    state.renderStates[kD3DRENDERSTATE_STENCILENABLE] = FALSE;
    state.renderStates[kD3DRENDERSTATE_TEXTUREFACTOR] = 0xFFFFFFFFu;
    state.renderStates[kD3DRENDERSTATE_CLIPPING] = TRUE;
    state.renderStates[kD3DRENDERSTATE_LIGHTING] = TRUE;
    state.renderStates[kD3DRENDERSTATE_EXTENTS] = FALSE;
    state.renderStates[kD3DRENDERSTATE_AMBIENT] = 0x00000000u;
    state.renderStates[kD3DRENDERSTATE_FOGVERTEXMODE] = kD3DFOG_NONE;
    state.renderStates[kD3DRENDERSTATE_COLORVERTEX] = TRUE;
    state.renderStates[kD3DRENDERSTATE_LOCALVIEWER] = TRUE;
    state.renderStates[kD3DRENDERSTATE_NORMALIZENORMALS] = FALSE;
    state.renderStates[kD3DRENDERSTATE_DIFFUSEMATERIALSOURCE] = kD3DMCS_COLOR1;
    state.renderStates[kD3DRENDERSTATE_SPECULARMATERIALSOURCE] = kD3DMCS_COLOR2;
    state.renderStates[kD3DRENDERSTATE_AMBIENTMATERIALSOURCE] = kD3DMCS_MATERIAL;
    state.renderStates[kD3DRENDERSTATE_EMISSIVEMATERIALSOURCE] = kD3DMCS_MATERIAL;

    // Texture stages 0 and 1 defaults.
    for (uint32_t s = 0; s < kMaxTextureStages; ++s) {
        TextureStageState& t = state.stages[s];
        t.colorOp = (s == 0u) ? kD3DTOP_MODULATE : kD3DTOP_DISABLE;
        t.colorArg1 = kD3DTA_TEXTURE;
        t.colorArg2 = kD3DTA_CURRENT;
        t.alphaOp = (s == 0u) ? kD3DTOP_SELECTARG1 : kD3DTOP_DISABLE;
        t.alphaArg1 = kD3DTA_TEXTURE;
        t.alphaArg2 = kD3DTA_CURRENT;
        t.texCoordIndex = s;
        t.addressU = kD3DTADDRESS_WRAP;
        t.addressV = kD3DTADDRESS_WRAP;
        t.borderColor = 0x00000000u;
        t.magFilter = kD3DTFG_POINT;
        t.minFilter = kD3DTFN_POINT;
        t.mipFilter = kD3DTFP_NONE;
        t.mipMapLodBias = 0u;
        t.maxMipLevel = 0u;
        t.maxAnisotropy = 1u;
        t.textureTransformFlags = 0u;

        state.textureTransforms[s] = MakeIdentityD3DMatrix();
        state.textures[s] = nullptr;
    }

    state.world = MakeIdentityD3DMatrix();
    state.view = MakeIdentityD3DMatrix();
    state.projection = MakeIdentityD3DMatrix();

    // Neutral white diffuse/ambient fallback material matching dx7_vb.cpp.
    state.material.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
    state.material.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
    state.material.specular = {0.0f, 0.0f, 0.0f, 0.0f};
    state.material.emissive = {0.0f, 0.0f, 0.0f, 0.0f};
    state.material.power = 0.0f;

    state.lightSetMask = 0u;
    state.lightEnabledMask = 0u;

    state.viewport.dwX = 0u;
    state.viewport.dwY = 0u;
    state.viewport.dwWidth = viewportWidth;
    state.viewport.dwHeight = viewportHeight;
    state.viewport.dvMinZ = 0.0f;
    state.viewport.dvMaxZ = 1.0f;

    return state;
}

void ReleaseLiveTextures(FfpState& state) noexcept {
    for (uint32_t s = 0; s < kMaxTextureStages; ++s) {
        if (state.textures[s]) {
            state.textures[s]->Release();
            state.textures[s] = nullptr;
        }
    }
}

void ResetLiveFfpState(
    FfpState& state,
    uint32_t viewportWidth,
    uint32_t viewportHeight,
    bool hasZBuffer
) noexcept {
    ReleaseLiveTextures(state);
    state = MakeDefaultFfpState(viewportWidth, viewportHeight, hasZBuffer);
}

HRESULT SetLiveRenderState(FfpState& state, DWORD stateType, DWORD value) noexcept {
    if (stateType == 0u || stateType >= kMaxRenderStateIndex) {
        return kDDERR_INVALIDPARAMS;
    }
    state.renderStates[stateType] = value;
    return kD3D_OK;
}

HRESULT GetLiveRenderState(const FfpState& state, DWORD stateType, DWORD* outValue) noexcept {
    if (!outValue || stateType == 0u || stateType >= kMaxRenderStateIndex) {
        return kDDERR_INVALIDPARAMS;
    }
    *outValue = state.renderStates[stateType];
    return kD3D_OK;
}

HRESULT SetLiveTextureStageState(FfpState& state, DWORD stage, DWORD stateType, DWORD value) noexcept {
    if (stage >= 8u) {
        return kDDERR_INVALIDPARAMS;
    }
    if (stage >= kMaxTextureStages) {
        // Stages 2..7 are beyond our 2-stage FFP caps; accept harmlessly as no-ops.
        return kD3D_OK;
    }

    TextureStageState& t = state.stages[stage];
    switch (stateType) {
        case kD3DTSS_COLOROP:               t.colorOp = value; break;
        case kD3DTSS_COLORARG1:             t.colorArg1 = value; break;
        case kD3DTSS_COLORARG2:             t.colorArg2 = value; break;
        case kD3DTSS_ALPHAOP:               t.alphaOp = value; break;
        case kD3DTSS_ALPHAARG1:             t.alphaArg1 = value; break;
        case kD3DTSS_ALPHAARG2:             t.alphaArg2 = value; break;
        case kD3DTSS_TEXCOORDINDEX:         t.texCoordIndex = value; break;
        case kD3DTSS_ADDRESS:               t.addressU = value; t.addressV = value; break;
        case kD3DTSS_ADDRESSU:              t.addressU = value; break;
        case kD3DTSS_ADDRESSV:              t.addressV = value; break;
        case kD3DTSS_BORDERCOLOR:           t.borderColor = value; break;
        case kD3DTSS_MAGFILTER:             t.magFilter = value; break;
        case kD3DTSS_MINFILTER:             t.minFilter = value; break;
        case kD3DTSS_MIPFILTER:             t.mipFilter = value; break;
        case kD3DTSS_MIPMAPLODBIAS:         t.mipMapLodBias = value; break;
        case kD3DTSS_MAXMIPLEVEL:           t.maxMipLevel = value; break;
        case kD3DTSS_MAXANISOTROPY:         t.maxAnisotropy = value; break;
        case kD3DTSS_TEXTURETRANSFORMFLAGS: t.textureTransformFlags = value; break;
        case kD3DTSS_BUMPENVMAT00:
        case kD3DTSS_BUMPENVMAT01:
        case kD3DTSS_BUMPENVMAT10:
        case kD3DTSS_BUMPENVMAT11:
            break;
        default:
            return kDDERR_INVALIDPARAMS;
    }
    return kD3D_OK;
}

HRESULT GetLiveTextureStageState(const FfpState& state, DWORD stage, DWORD stateType, DWORD* outValue) noexcept {
    if (!outValue || stage >= 8u) {
        return kDDERR_INVALIDPARAMS;
    }
    if (stage >= kMaxTextureStages) {
        if (stateType == kD3DTSS_COLOROP || stateType == kD3DTSS_ALPHAOP) {
            *outValue = kD3DTOP_DISABLE;
        } else {
            *outValue = 0u;
        }
        return kD3D_OK;
    }

    const TextureStageState& t = state.stages[stage];
    switch (stateType) {
        case kD3DTSS_COLOROP:               *outValue = t.colorOp; break;
        case kD3DTSS_COLORARG1:             *outValue = t.colorArg1; break;
        case kD3DTSS_COLORARG2:             *outValue = t.colorArg2; break;
        case kD3DTSS_ALPHAOP:               *outValue = t.alphaOp; break;
        case kD3DTSS_ALPHAARG1:             *outValue = t.alphaArg1; break;
        case kD3DTSS_ALPHAARG2:             *outValue = t.alphaArg2; break;
        case kD3DTSS_TEXCOORDINDEX:         *outValue = t.texCoordIndex; break;
        case kD3DTSS_ADDRESS:               *outValue = t.addressU; break;
        case kD3DTSS_ADDRESSU:              *outValue = t.addressU; break;
        case kD3DTSS_ADDRESSV:              *outValue = t.addressV; break;
        case kD3DTSS_BORDERCOLOR:           *outValue = t.borderColor; break;
        case kD3DTSS_MAGFILTER:             *outValue = t.magFilter; break;
        case kD3DTSS_MINFILTER:             *outValue = t.minFilter; break;
        case kD3DTSS_MIPFILTER:             *outValue = t.mipFilter; break;
        case kD3DTSS_MIPMAPLODBIAS:         *outValue = t.mipMapLodBias; break;
        case kD3DTSS_MAXMIPLEVEL:           *outValue = t.maxMipLevel; break;
        case kD3DTSS_MAXANISOTROPY:         *outValue = t.maxAnisotropy; break;
        case kD3DTSS_TEXTURETRANSFORMFLAGS: *outValue = t.textureTransformFlags; break;
        case kD3DTSS_BUMPENVMAT00:
        case kD3DTSS_BUMPENVMAT01:
        case kD3DTSS_BUMPENVMAT10:
        case kD3DTSS_BUMPENVMAT11:
            *outValue = 0u;
            break;
        default:
            return kDDERR_INVALIDPARAMS;
    }
    return kD3D_OK;
}

HRESULT SetLiveTexture(
    FfpState& state,
    DWORD stage,
    IDirectDrawSurface7* texture,
    IDirectDrawSurface7** outReplaced
) noexcept {
    if (outReplaced) {
        *outReplaced = nullptr;
    }
    if (stage >= 8u) {
        return kDDERR_INVALIDPARAMS;
    }
    if (stage >= kMaxTextureStages) {
        return kD3D_OK;
    }
    if (texture) {
        texture->AddRef();
    }
    IDirectDrawSurface7* prev = state.textures[stage];
    state.textures[stage] = texture;
    if (prev) {
        if (outReplaced) {
            *outReplaced = prev;
        } else {
            prev->Release();
        }
    }
    return kD3D_OK;
}

HRESULT GetLiveTexture(const FfpState& state, DWORD stage, IDirectDrawSurface7** outTexture) noexcept {
    if (!outTexture || stage >= 8u) {
        return kDDERR_INVALIDPARAMS;
    }
    *outTexture = nullptr;
    if (stage >= kMaxTextureStages) {
        return kD3D_OK;
    }
    IDirectDrawSurface7* tex = state.textures[stage];
    if (tex) {
        tex->AddRef();
    }
    *outTexture = tex;
    return kD3D_OK;
}

HRESULT SetLiveTransform(FfpState& state, DWORD transformType, const D3DMATRIX& matrix) noexcept {
    switch (transformType) {
        case kD3DTRANSFORMSTATE_WORLD:      state.world = matrix; return kD3D_OK;
        case kD3DTRANSFORMSTATE_VIEW:       state.view = matrix; return kD3D_OK;
        case kD3DTRANSFORMSTATE_PROJECTION: state.projection = matrix; return kD3D_OK;
        case kD3DTRANSFORMSTATE_TEXTURE0:   state.textureTransforms[0] = matrix; return kD3D_OK;
        case kD3DTRANSFORMSTATE_TEXTURE1:   state.textureTransforms[1] = matrix; return kD3D_OK;
        default:
            return kDDERR_INVALIDPARAMS;
    }
}

HRESULT GetLiveTransform(const FfpState& state, DWORD transformType, D3DMATRIX* outMatrix) noexcept {
    if (!outMatrix) {
        return kDDERR_INVALIDPARAMS;
    }
    switch (transformType) {
        case kD3DTRANSFORMSTATE_WORLD:      *outMatrix = state.world; return kD3D_OK;
        case kD3DTRANSFORMSTATE_VIEW:       *outMatrix = state.view; return kD3D_OK;
        case kD3DTRANSFORMSTATE_PROJECTION: *outMatrix = state.projection; return kD3D_OK;
        case kD3DTRANSFORMSTATE_TEXTURE0:   *outMatrix = state.textureTransforms[0]; return kD3D_OK;
        case kD3DTRANSFORMSTATE_TEXTURE1:   *outMatrix = state.textureTransforms[1]; return kD3D_OK;
        default:
            return kDDERR_INVALIDPARAMS;
    }
}

HRESULT MultiplyLiveTransform(FfpState& state, DWORD transformType, const D3DMATRIX& matrix) noexcept {
    D3DMATRIX current{};
    const HRESULT hr = GetLiveTransform(state, transformType, &current);
    if (FAILED(hr)) {
        return hr;
    }
    // Direct3D 7 MultiplyTransform order: newMatrix = passedMatrix * currentMatrix.
    return SetLiveTransform(state, transformType, MultiplyD3DMatrix(matrix, current));
}

HRESULT SetLiveMaterial(FfpState& state, const D3DMATERIAL7& material) noexcept {
    state.material = material;
    return kD3D_OK;
}

HRESULT GetLiveMaterial(const FfpState& state, D3DMATERIAL7* outMaterial) noexcept {
    if (!outMaterial) {
        return kDDERR_INVALIDPARAMS;
    }
    *outMaterial = state.material;
    return kD3D_OK;
}

HRESULT SetLiveLight(FfpState& state, DWORD lightIndex, const D3DLIGHT7& light) noexcept {
    if (lightIndex >= kMaxLights) {
        return kDDERR_INVALIDPARAMS;
    }
    state.lights[lightIndex] = light;
    state.lightSetMask |= static_cast<uint8_t>(1u << lightIndex);
    return kD3D_OK;
}

HRESULT GetLiveLight(const FfpState& state, DWORD lightIndex, D3DLIGHT7* outLight) noexcept {
    if (!outLight || lightIndex >= kMaxLights) {
        return kDDERR_INVALIDPARAMS;
    }
    if ((state.lightSetMask & static_cast<uint8_t>(1u << lightIndex)) == 0u) {
        return kDDERR_INVALIDPARAMS;
    }
    *outLight = state.lights[lightIndex];
    return kD3D_OK;
}

HRESULT SetLiveLightEnable(FfpState& state, DWORD lightIndex, BOOL enable) noexcept {
    if (lightIndex >= kMaxLights) {
        return kDDERR_INVALIDPARAMS;
    }
    const uint8_t bit = static_cast<uint8_t>(1u << lightIndex);
    if (enable != FALSE) {
        // Direct3D 7 creates a default directional light if enabling an unset slot.
        if ((state.lightSetMask & bit) == 0u) {
            D3DLIGHT7 defLight{};
            defLight.dltType = kD3DLIGHT_DIRECTIONAL;
            defLight.dcvDiffuse = {1.0f, 1.0f, 1.0f, 0.0f};
            defLight.dvDirection = {0.0f, 0.0f, 1.0f};
            state.lights[lightIndex] = defLight;
            state.lightSetMask |= bit;
        }
        state.lightEnabledMask |= bit;
    } else {
        state.lightEnabledMask &= static_cast<uint8_t>(~bit);
    }
    return kD3D_OK;
}

HRESULT GetLiveLightEnable(const FfpState& state, DWORD lightIndex, BOOL* outEnable) noexcept {
    if (!outEnable || lightIndex >= kMaxLights) {
        return kDDERR_INVALIDPARAMS;
    }
    const uint8_t bit = static_cast<uint8_t>(1u << lightIndex);
    *outEnable = ((state.lightEnabledMask & bit) != 0u) ? TRUE : FALSE;
    return kD3D_OK;
}

HRESULT SetLiveViewport(FfpState& state, const D3DVIEWPORT7& viewport) noexcept {
    if (viewport.dwWidth == 0u || viewport.dwHeight == 0u) {
        return kDDERR_INVALIDPARAMS;
    }
    state.viewport = viewport;
    return kD3D_OK;
}

HRESULT GetLiveViewport(const FfpState& state, D3DVIEWPORT7* outViewport) noexcept {
    if (!outViewport) {
        return kDDERR_INVALIDPARAMS;
    }
    *outViewport = state.viewport;
    return kD3D_OK;
}

HRESULT ValidateFfpDevice(const FfpState& state, DWORD* outNumPasses) noexcept {
    if (!outNumPasses) {
        return kDDERR_INVALIDPARAMS;
    }

    for (uint32_t s = 0; s < kMaxTextureStages; ++s) {
        const TextureStageState& t = state.stages[s];
        if (t.colorOp == kD3DTOP_DISABLE) {
            break;
        }
        if (!IsSupportedTextureOp(t.colorOp)) {
            *outNumPasses = 0u;
            return kD3DERR_UNSUPPORTEDCOLOROPERATION;
        }
        if (!IsSupportedTextureArg(t.colorArg1) || !IsSupportedTextureArg(t.colorArg2)) {
            *outNumPasses = 0u;
            return kD3DERR_UNSUPPORTEDCOLORARG;
        }
        if (!IsSupportedTextureOp(t.alphaOp)) {
            *outNumPasses = 0u;
            return kD3DERR_UNSUPPORTEDALPHAOPERATION;
        }
        if (t.alphaOp != kD3DTOP_DISABLE) {
            if (!IsSupportedTextureArg(t.alphaArg1) || !IsSupportedTextureArg(t.alphaArg2)) {
                *outNumPasses = 0u;
                return kD3DERR_UNSUPPORTEDALPHAARG;
            }
        }
    }

    *outNumPasses = 1u;
    return kD3D_OK;
}

// ---------------------------------------------------------------------------
// StateBlockRecord & StateBlockManager
// ---------------------------------------------------------------------------

StateBlockRecord::~StateBlockRecord() noexcept {
    ReleaseTextures();
}

StateBlockRecord::StateBlockRecord(StateBlockRecord&& other) noexcept
    : renderStates(std::move(other.renderStates)),
      tss(std::move(other.tss)),
      textures(std::move(other.textures)),
      transforms(std::move(other.transforms)),
      hasMaterial(other.hasMaterial),
      material(other.material),
      lights(std::move(other.lights)),
      lightEnables(std::move(other.lightEnables)),
      hasViewport(other.hasViewport),
      viewport(other.viewport) {
    other.textures.clear();
    other.hasMaterial = false;
    other.hasViewport = false;
}

StateBlockRecord& StateBlockRecord::operator=(StateBlockRecord&& other) noexcept {
    if (this != &other) {
        ReleaseTextures();
        renderStates = std::move(other.renderStates);
        tss = std::move(other.tss);
        textures = std::move(other.textures);
        transforms = std::move(other.transforms);
        hasMaterial = other.hasMaterial;
        material = other.material;
        lights = std::move(other.lights);
        lightEnables = std::move(other.lightEnables);
        hasViewport = other.hasViewport;
        viewport = other.viewport;
        other.textures.clear();
        other.hasMaterial = false;
        other.hasViewport = false;
    }
    return *this;
}

void StateBlockRecord::ReleaseTextures() noexcept {
    for (auto& entry : textures) {
        if (entry.texture) {
            entry.texture->Release();
            entry.texture = nullptr;
        }
    }
}

void StateBlockRecord::Clear() noexcept {
    ReleaseTextures();
    renderStates.clear();
    tss.clear();
    textures.clear();
    transforms.clear();
    hasMaterial = false;
    material = D3DMATERIAL7{};
    lights.clear();
    lightEnables.clear();
    hasViewport = false;
    viewport = D3DVIEWPORT7{};
}

StateBlockManager::~StateBlockManager() {
    Reset();
}

void StateBlockManager::Reset() noexcept {
    recordingBlock_.Clear();
    recording_ = false;
    for (auto& kv : blocks_) {
        kv.second.Clear();
    }
    blocks_.clear();
}

DWORD StateBlockManager::AllocateHandle() noexcept {
    while (nextHandle_ == 0u || blocks_.find(nextHandle_) != blocks_.end()) {
        ++nextHandle_;
    }
    return nextHandle_++;
}

HRESULT StateBlockManager::CreateStateBlock(
    DWORD blockType,
    const FfpState& liveState,
    DWORD* outHandle
) {
    if (recording_) {
        return kD3DERR_INBEGINSTATEBLOCK;
    }
    if (!outHandle) {
        return kDDERR_INVALIDPARAMS;
    }
    *outHandle = 0u;

    if (blockType != kD3DSBT_ALL &&
        blockType != kD3DSBT_PIXELSTATE &&
        blockType != kD3DSBT_VERTEXSTATE) {
        return kDDERR_INVALIDPARAMS;
    }

    StateBlockRecord rec{};

    if (blockType == kD3DSBT_ALL) {
        // Capture all render states in our flat POD table.
        rec.renderStates.reserve(kMaxRenderStateIndex - 1u);
        for (DWORD rs = 1u; rs < kMaxRenderStateIndex; ++rs) {
            rec.renderStates.push_back({rs, liveState.renderStates[rs]});
        }

        // Capture all TSS for stages 0..1.
        for (DWORD s = 0u; s < kMaxTextureStages; ++s) {
            for (DWORD ts : kPixelTssStates) {
                DWORD val = 0u;
                GetLiveTextureStageState(liveState, s, ts, &val);
                rec.tss.push_back({s, ts, val});
            }
            for (DWORD ts : kVertexTssStates) {
                DWORD val = 0u;
                GetLiveTextureStageState(liveState, s, ts, &val);
                rec.tss.push_back({s, ts, val});
            }
        }

        // Capture COM-refcounted bound textures for stages 0..1.
        for (DWORD s = 0u; s < kMaxTextureStages; ++s) {
            IDirectDrawSurface7* tex = liveState.textures[s];
            if (tex) {
                tex->AddRef();
            }
            rec.textures.push_back({s, tex});
        }

        // Capture transforms.
        for (DWORD tt : kAllTrackedTransforms) {
            D3DMATRIX m{};
            if (SUCCEEDED(GetLiveTransform(liveState, tt, &m))) {
                rec.transforms.push_back({tt, m});
            }
        }

        // Capture material, lights, light enables, and viewport.
        rec.hasMaterial = true;
        rec.material = liveState.material;

        for (DWORD i = 0u; i < kMaxLights; ++i) {
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            if ((liveState.lightSetMask & bit) != 0u) {
                rec.lights.push_back({i, liveState.lights[i]});
            }
            rec.lightEnables.push_back({i, ((liveState.lightEnabledMask & bit) != 0u) ? TRUE : FALSE});
        }

        rec.hasViewport = true;
        rec.viewport = liveState.viewport;
    } else if (blockType == kD3DSBT_PIXELSTATE) {
        rec.renderStates.reserve(sizeof(kPixelRenderStates) / sizeof(kPixelRenderStates[0]));
        for (DWORD rs : kPixelRenderStates) {
            rec.renderStates.push_back({rs, liveState.renderStates[rs]});
        }
        for (DWORD s = 0u; s < kMaxTextureStages; ++s) {
            for (DWORD ts : kPixelTssStates) {
                DWORD val = 0u;
                GetLiveTextureStageState(liveState, s, ts, &val);
                rec.tss.push_back({s, ts, val});
            }
        }
    } else if (blockType == kD3DSBT_VERTEXSTATE) {
        rec.renderStates.reserve(sizeof(kVertexRenderStates) / sizeof(kVertexRenderStates[0]));
        for (DWORD rs : kVertexRenderStates) {
            rec.renderStates.push_back({rs, liveState.renderStates[rs]});
        }
        for (DWORD s = 0u; s < kMaxTextureStages; ++s) {
            for (DWORD ts : kVertexTssStates) {
                DWORD val = 0u;
                GetLiveTextureStageState(liveState, s, ts, &val);
                rec.tss.push_back({s, ts, val});
            }
        }
        for (DWORD i = 0u; i < kMaxLights; ++i) {
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            if ((liveState.lightSetMask & bit) != 0u) {
                rec.lights.push_back({i, liveState.lights[i]});
            }
            rec.lightEnables.push_back({i, ((liveState.lightEnabledMask & bit) != 0u) ? TRUE : FALSE});
        }
    }

    const DWORD handle = AllocateHandle();
    blocks_.emplace(handle, std::move(rec));
    *outHandle = handle;
    return kD3D_OK;
}

HRESULT StateBlockManager::BeginStateBlock(StateBlockRecord* outDiscarded) {
    if (recording_) {
        return kD3DERR_INBEGINSTATEBLOCK;
    }
    if (outDiscarded != nullptr) {
        *outDiscarded = std::move(recordingBlock_);
    } else {
        recordingBlock_.Clear();
    }
    recording_ = true;
    return kD3D_OK;
}

HRESULT StateBlockManager::EndStateBlock(DWORD* outHandle) {
    if (!recording_) {
        return kD3DERR_NOTINBEGINSTATEBLOCK;
    }
    if (!outHandle) {
        return kDDERR_INVALIDPARAMS;
    }

    const DWORD handle = AllocateHandle();
    blocks_.emplace(handle, std::move(recordingBlock_));
    recordingBlock_.Clear();
    recording_ = false;
    *outHandle = handle;
    return kD3D_OK;
}

HRESULT StateBlockManager::ApplyStateBlock(
    DWORD handle,
    FfpState& liveState,
    IDirectDrawSurface7** outReplacedTextures,
    size_t replacedCapacity,
    size_t* outReplacedCount
) {
    if (outReplacedCount) {
        *outReplacedCount = 0u;
    }
    if (recording_) {
        return kD3DERR_INBEGINSTATEBLOCK;
    }
    if (handle == 0u) {
        return kD3DERR_INVALIDSTATEBLOCK;
    }
    auto it = blocks_.find(handle);
    if (it == blocks_.end()) {
        return kD3DERR_INVALIDSTATEBLOCK;
    }

    const StateBlockRecord& rec = it->second;
    for (const auto& rs : rec.renderStates) {
        SetLiveRenderState(liveState, rs.state, rs.value);
    }
    for (const auto& t : rec.tss) {
        SetLiveTextureStageState(liveState, t.stage, t.state, t.value);
    }
    for (const auto& tex : rec.textures) {
        if (outReplacedTextures != nullptr && outReplacedCount != nullptr) {
            IDirectDrawSurface7* prev = nullptr;
            SetLiveTexture(liveState, tex.stage, tex.texture, &prev);
            if (prev != nullptr) {
                if (*outReplacedCount < replacedCapacity) {
                    outReplacedTextures[(*outReplacedCount)++] = prev;
                } else {
                    prev->Release();
                }
            }
        } else {
            SetLiveTexture(liveState, tex.stage, tex.texture);
        }
    }
    for (const auto& tr : rec.transforms) {
        SetLiveTransform(liveState, tr.type, tr.matrix);
    }
    if (rec.hasMaterial) {
        SetLiveMaterial(liveState, rec.material);
    }
    for (const auto& l : rec.lights) {
        SetLiveLight(liveState, l.index, l.light);
    }
    for (const auto& le : rec.lightEnables) {
        SetLiveLightEnable(liveState, le.index, le.enabled);
    }
    if (rec.hasViewport) {
        SetLiveViewport(liveState, rec.viewport);
    }
    return kD3D_OK;
}

HRESULT StateBlockManager::CaptureStateBlock(
    DWORD handle,
    const FfpState& liveState,
    IDirectDrawSurface7** outReplacedTextures,
    size_t replacedCapacity,
    size_t* outReplacedCount
) {
    if (outReplacedCount) {
        *outReplacedCount = 0u;
    }
    if (recording_) {
        return kD3DERR_INBEGINSTATEBLOCK;
    }
    if (handle == 0u) {
        return kD3DERR_INVALIDSTATEBLOCK;
    }
    auto it = blocks_.find(handle);
    if (it == blocks_.end()) {
        return kD3DERR_INVALIDSTATEBLOCK;
    }

    StateBlockRecord& rec = it->second;
    for (auto& rs : rec.renderStates) {
        GetLiveRenderState(liveState, rs.state, &rs.value);
    }
    for (auto& t : rec.tss) {
        GetLiveTextureStageState(liveState, t.stage, t.state, &t.value);
    }
    for (auto& tex : rec.textures) {
        if (tex.stage < kMaxTextureStages) {
            IDirectDrawSurface7* liveTex = liveState.textures[tex.stage];
            if (liveTex) {
                liveTex->AddRef();
            }
            IDirectDrawSurface7* prev = tex.texture;
            tex.texture = liveTex;
            if (prev) {
                if (outReplacedTextures != nullptr &&
                    outReplacedCount != nullptr &&
                    *outReplacedCount < replacedCapacity) {
                    outReplacedTextures[(*outReplacedCount)++] = prev;
                } else {
                    prev->Release();
                }
            }
        }
    }
    for (auto& tr : rec.transforms) {
        GetLiveTransform(liveState, tr.type, &tr.matrix);
    }
    if (rec.hasMaterial) {
        rec.material = liveState.material;
    }
    for (auto& l : rec.lights) {
        if (l.index < kMaxLights && (liveState.lightSetMask & static_cast<uint8_t>(1u << l.index)) != 0u) {
            l.light = liveState.lights[l.index];
        }
    }
    for (auto& le : rec.lightEnables) {
        GetLiveLightEnable(liveState, le.index, &le.enabled);
    }
    if (rec.hasViewport) {
        rec.viewport = liveState.viewport;
    }
    return kD3D_OK;
}

HRESULT StateBlockManager::DeleteStateBlock(DWORD handle, StateBlockRecord* outDeleted) {
    if (recording_) {
        return kD3DERR_INBEGINSTATEBLOCK;
    }
    if (handle == 0u) {
        return kD3DERR_INVALIDSTATEBLOCK;
    }
    auto it = blocks_.find(handle);
    if (it == blocks_.end()) {
        return kD3DERR_INVALIDSTATEBLOCK;
    }
    if (outDeleted != nullptr) {
        *outDeleted = std::move(it->second);
    } else {
        it->second.Clear();
    }
    blocks_.erase(it);
    return kD3D_OK;
}

HRESULT StateBlockManager::RecordRenderState(DWORD stateType, DWORD value) {
    if (!recording_) {
        return kD3DERR_NOTINBEGINSTATEBLOCK;
    }
    if (stateType == 0u || stateType >= kMaxRenderStateIndex) {
        return kDDERR_INVALIDPARAMS;
    }
    for (auto& entry : recordingBlock_.renderStates) {
        if (entry.state == stateType) {
            entry.value = value;
            return kD3D_OK;
        }
    }
    recordingBlock_.renderStates.push_back({stateType, value});
    return kD3D_OK;
}

HRESULT StateBlockManager::RecordTextureStageState(DWORD stage, DWORD stateType, DWORD value) {
    if (!recording_) {
        return kD3DERR_NOTINBEGINSTATEBLOCK;
    }
    if (stage >= 8u) {
        return kDDERR_INVALIDPARAMS;
    }
    if (stage >= kMaxTextureStages) {
        return kD3D_OK;
    }

    // D3DTSS_ADDRESS expands to both ADDRESSU and ADDRESSV.
    if (stateType == kD3DTSS_ADDRESS) {
        RecordTextureStageState(stage, kD3DTSS_ADDRESSU, value);
        return RecordTextureStageState(stage, kD3DTSS_ADDRESSV, value);
    }

    switch (stateType) {
        case kD3DTSS_COLOROP:
        case kD3DTSS_COLORARG1:
        case kD3DTSS_COLORARG2:
        case kD3DTSS_ALPHAOP:
        case kD3DTSS_ALPHAARG1:
        case kD3DTSS_ALPHAARG2:
        case kD3DTSS_BUMPENVMAT00:
        case kD3DTSS_BUMPENVMAT01:
        case kD3DTSS_BUMPENVMAT10:
        case kD3DTSS_BUMPENVMAT11:
        case kD3DTSS_TEXCOORDINDEX:
        case kD3DTSS_ADDRESSU:
        case kD3DTSS_ADDRESSV:
        case kD3DTSS_BORDERCOLOR:
        case kD3DTSS_MAGFILTER:
        case kD3DTSS_MINFILTER:
        case kD3DTSS_MIPFILTER:
        case kD3DTSS_MIPMAPLODBIAS:
        case kD3DTSS_MAXMIPLEVEL:
        case kD3DTSS_MAXANISOTROPY:
        case kD3DTSS_TEXTURETRANSFORMFLAGS:
            break;
        default:
            return kDDERR_INVALIDPARAMS;
    }

    for (auto& entry : recordingBlock_.tss) {
        if (entry.stage == stage && entry.state == stateType) {
            entry.value = value;
            return kD3D_OK;
        }
    }
    recordingBlock_.tss.push_back({stage, stateType, value});
    return kD3D_OK;
}

HRESULT StateBlockManager::RecordTexture(
    DWORD stage,
    IDirectDrawSurface7* texture,
    IDirectDrawSurface7** outReplaced
) {
    if (outReplaced) {
        *outReplaced = nullptr;
    }
    if (!recording_) {
        return kD3DERR_NOTINBEGINSTATEBLOCK;
    }
    if (stage >= 8u) {
        return kDDERR_INVALIDPARAMS;
    }
    if (stage >= kMaxTextureStages) {
        return kD3D_OK;
    }

    if (texture) {
        texture->AddRef();
    }
    for (auto& entry : recordingBlock_.textures) {
        if (entry.stage == stage) {
            IDirectDrawSurface7* prev = entry.texture;
            entry.texture = texture;
            if (prev) {
                if (outReplaced) {
                    *outReplaced = prev;
                } else {
                    prev->Release();
                }
            }
            return kD3D_OK;
        }
    }
    recordingBlock_.textures.push_back({stage, texture});
    return kD3D_OK;
}

HRESULT StateBlockManager::RecordTransform(DWORD transformType, const D3DMATRIX& matrix) {
    if (!recording_) {
        return kD3DERR_NOTINBEGINSTATEBLOCK;
    }
    switch (transformType) {
        case kD3DTRANSFORMSTATE_WORLD:
        case kD3DTRANSFORMSTATE_VIEW:
        case kD3DTRANSFORMSTATE_PROJECTION:
        case kD3DTRANSFORMSTATE_TEXTURE0:
        case kD3DTRANSFORMSTATE_TEXTURE1:
            break;
        default:
            return kDDERR_INVALIDPARAMS;
    }
    for (auto& entry : recordingBlock_.transforms) {
        if (entry.type == transformType) {
            entry.matrix = matrix;
            return kD3D_OK;
        }
    }
    recordingBlock_.transforms.push_back({transformType, matrix});
    return kD3D_OK;
}

HRESULT StateBlockManager::RecordMaterial(const D3DMATERIAL7& material) {
    if (!recording_) {
        return kD3DERR_NOTINBEGINSTATEBLOCK;
    }
    recordingBlock_.hasMaterial = true;
    recordingBlock_.material = material;
    return kD3D_OK;
}

HRESULT StateBlockManager::RecordLight(DWORD lightIndex, const D3DLIGHT7& light) {
    if (!recording_) {
        return kD3DERR_NOTINBEGINSTATEBLOCK;
    }
    if (lightIndex >= kMaxLights) {
        return kDDERR_INVALIDPARAMS;
    }
    for (auto& entry : recordingBlock_.lights) {
        if (entry.index == lightIndex) {
            entry.light = light;
            return kD3D_OK;
        }
    }
    recordingBlock_.lights.push_back({lightIndex, light});
    return kD3D_OK;
}

HRESULT StateBlockManager::RecordLightEnable(DWORD lightIndex, BOOL enable) {
    if (!recording_) {
        return kD3DERR_NOTINBEGINSTATEBLOCK;
    }
    if (lightIndex >= kMaxLights) {
        return kDDERR_INVALIDPARAMS;
    }
    const BOOL norm = (enable != FALSE) ? TRUE : FALSE;
    for (auto& entry : recordingBlock_.lightEnables) {
        if (entry.index == lightIndex) {
            entry.enabled = norm;
            return kD3D_OK;
        }
    }
    recordingBlock_.lightEnables.push_back({lightIndex, norm});
    return kD3D_OK;
}

HRESULT StateBlockManager::RecordViewport(const D3DVIEWPORT7& viewport) {
    if (!recording_) {
        return kD3DERR_NOTINBEGINSTATEBLOCK;
    }
    if (viewport.dwWidth == 0u || viewport.dwHeight == 0u) {
        return kDDERR_INVALIDPARAMS;
    }
    recordingBlock_.hasViewport = true;
    recordingBlock_.viewport = viewport;
    return kD3D_OK;
}

// ---------------------------------------------------------------------------
// Dispatch Helpers (Recording vs Live)
// ---------------------------------------------------------------------------

HRESULT DispatchSetRenderState(FfpState& live, StateBlockManager& sb, DWORD stateType, DWORD value) {
    return sb.IsRecording()
        ? sb.RecordRenderState(stateType, value)
        : SetLiveRenderState(live, stateType, value);
}

HRESULT DispatchSetTextureStageState(FfpState& live, StateBlockManager& sb, DWORD stage, DWORD stateType, DWORD value) {
    return sb.IsRecording()
        ? sb.RecordTextureStageState(stage, stateType, value)
        : SetLiveTextureStageState(live, stage, stateType, value);
}

HRESULT DispatchSetTexture(
    FfpState& live,
    StateBlockManager& sb,
    DWORD stage,
    IDirectDrawSurface7* texture,
    IDirectDrawSurface7** outReplaced
) {
    return sb.IsRecording()
        ? sb.RecordTexture(stage, texture, outReplaced)
        : SetLiveTexture(live, stage, texture, outReplaced);
}

HRESULT DispatchSetTransform(FfpState& live, StateBlockManager& sb, DWORD transformType, const D3DMATRIX& matrix) {
    return sb.IsRecording()
        ? sb.RecordTransform(transformType, matrix)
        : SetLiveTransform(live, transformType, matrix);
}

HRESULT DispatchSetMaterial(FfpState& live, StateBlockManager& sb, const D3DMATERIAL7& material) {
    return sb.IsRecording()
        ? sb.RecordMaterial(material)
        : SetLiveMaterial(live, material);
}

HRESULT DispatchSetLight(FfpState& live, StateBlockManager& sb, DWORD lightIndex, const D3DLIGHT7& light) {
    return sb.IsRecording()
        ? sb.RecordLight(lightIndex, light)
        : SetLiveLight(live, lightIndex, light);
}

HRESULT DispatchSetLightEnable(FfpState& live, StateBlockManager& sb, DWORD lightIndex, BOOL enable) {
    return sb.IsRecording()
        ? sb.RecordLightEnable(lightIndex, enable)
        : SetLiveLightEnable(live, lightIndex, enable);
}

HRESULT DispatchSetViewport(FfpState& live, StateBlockManager& sb, const D3DVIEWPORT7& viewport) {
    return sb.IsRecording()
        ? sb.RecordViewport(viewport)
        : SetLiveViewport(live, viewport);
}

// ---------------------------------------------------------------------------
// Hashed D3D11 State-Object Key & Descriptor Builders
// ---------------------------------------------------------------------------

BlendStateKey BuildBlendStateKey(const FfpState& state) noexcept {
    BlendStateKey k{};
    k.blendEnable = (state.renderStates[kD3DRENDERSTATE_ALPHABLENDENABLE] != 0u) ? 1u : 0u;
    if (k.blendEnable != 0u) {
        DWORD src = state.renderStates[kD3DRENDERSTATE_SRCBLEND];
        DWORD dst = state.renderStates[kD3DRENDERSTATE_DESTBLEND];
        if (src == kD3DBLEND_BOTHSRCALPHA) {
            src = kD3DBLEND_SRCALPHA;
            dst = kD3DBLEND_INVSRCALPHA;
        } else if (src == kD3DBLEND_BOTHINVSRCALPHA) {
            src = kD3DBLEND_INVSRCALPHA;
            dst = kD3DBLEND_SRCALPHA;
        }
        k.srcBlend = static_cast<uint8_t>(std::clamp<DWORD>(src, kD3DBLEND_ZERO, kD3DBLEND_BOTHINVSRCALPHA));
        k.dstBlend = static_cast<uint8_t>(std::clamp<DWORD>(dst, kD3DBLEND_ZERO, kD3DBLEND_BOTHINVSRCALPHA));
    } else {
        k.srcBlend = static_cast<uint8_t>(kD3DBLEND_ONE);
        k.dstBlend = static_cast<uint8_t>(kD3DBLEND_ZERO);
    }
    k.pad = 0u;
    return k;
}

DepthStencilStateKey BuildDepthStencilStateKey(const FfpState& state, bool hasDepthBuffer) noexcept {
    DepthStencilStateKey k{};
    const bool zEnabled = hasDepthBuffer && (state.renderStates[kD3DRENDERSTATE_ZENABLE] != kD3DZB_FALSE);
    k.depthEnable = zEnabled ? 1u : 0u;
    k.depthWriteEnable = (zEnabled && state.renderStates[kD3DRENDERSTATE_ZWRITEENABLE] != 0u) ? 1u : 0u;
    const DWORD zfunc = state.renderStates[kD3DRENDERSTATE_ZFUNC];
    k.depthFunc = zEnabled
        ? static_cast<uint8_t>(std::clamp<DWORD>(zfunc, kD3DCMP_NEVER, kD3DCMP_ALWAYS))
        : static_cast<uint8_t>(kD3DCMP_ALWAYS);
    k.pad = 0u;
    return k;
}

RasterizerStateKey BuildRasterizerStateKey(const FfpState& state, bool isTransformed) noexcept {
    RasterizerStateKey k{};
    const DWORD fill = state.renderStates[kD3DRENDERSTATE_FILLMODE];
    const DWORD cull = state.renderStates[kD3DRENDERSTATE_CULLMODE];
    k.fillMode = static_cast<uint8_t>(std::clamp<DWORD>(fill, kD3DFILL_POINT, kD3DFILL_SOLID));
    k.cullMode = static_cast<uint8_t>(std::clamp<DWORD>(cull, kD3DCULL_NONE, kD3DCULL_CCW));
    k.depthClipEnable = (!isTransformed && state.renderStates[kD3DRENDERSTATE_CLIPPING] != 0u) ? 1u : 0u;
    const DWORD zbias = std::min<DWORD>(state.renderStates[kD3DRENDERSTATE_ZBIAS], 16u);
    k.depthBias = static_cast<int8_t>(zbias);
    return k;
}

SamplerStateKey BuildSamplerStateKey(
    const TextureStageState& tss,
    uint32_t configuredAnisotropy
) noexcept {
    SamplerStateKey k{};
    k.magFilter = static_cast<uint8_t>(std::min<DWORD>(tss.magFilter, 5u));
    k.minFilter = static_cast<uint8_t>(std::min<DWORD>(tss.minFilter, 5u));
    k.mipFilter = static_cast<uint8_t>(std::min<DWORD>(tss.mipFilter, 3u));
    k.addressU = static_cast<uint8_t>(std::clamp<DWORD>(tss.addressU, kD3DTADDRESS_WRAP, kD3DTADDRESS_BORDER));
    k.addressV = static_cast<uint8_t>(std::clamp<DWORD>(tss.addressV, kD3DTADDRESS_WRAP, kD3DTADDRESS_BORDER));
    const uint32_t aniso = std::clamp<uint32_t>(configuredAnisotropy, 1u, 16u);
    k.maxAnisotropy = static_cast<uint8_t>(aniso);
    k.maxMipLevel = static_cast<uint16_t>(std::min<DWORD>(tss.maxMipLevel, 15u));
    k.borderColor = (k.addressU == kD3DTADDRESS_BORDER || k.addressV == kD3DTADDRESS_BORDER)
        ? tss.borderColor
        : 0u;
    k.lodBiasBits = tss.mipMapLodBias;
    return k;
}

D3D11_BLEND_DESC BuildD3D11BlendDesc(const BlendStateKey& key) noexcept {
    D3D11_BLEND_DESC desc{};
    desc.AlphaToCoverageEnable = FALSE;
    desc.IndependentBlendEnable = FALSE;
    auto& rt = desc.RenderTarget[0];
    rt.BlendEnable = (key.blendEnable != 0u) ? TRUE : FALSE;
    rt.SrcBlend = MapDx7BlendColor(key.srcBlend);
    rt.DestBlend = MapDx7BlendColor(key.dstBlend);
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = MapDx7BlendAlpha(key.srcBlend);
    rt.DestBlendAlpha = MapDx7BlendAlpha(key.dstBlend);
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    return desc;
}

D3D11_DEPTH_STENCIL_DESC BuildD3D11DepthStencilDesc(const DepthStencilStateKey& key) noexcept {
    D3D11_DEPTH_STENCIL_DESC desc{};
    desc.DepthEnable = (key.depthEnable != 0u) ? TRUE : FALSE;
    desc.DepthWriteMask = (key.depthWriteEnable != 0u)
        ? D3D11_DEPTH_WRITE_MASK_ALL
        : D3D11_DEPTH_WRITE_MASK_ZERO;
    desc.DepthFunc = MapDx7Comparison(key.depthFunc);
    desc.StencilEnable = FALSE;
    desc.StencilReadMask = D3D11_DEFAULT_STENCIL_READ_MASK;
    desc.StencilWriteMask = D3D11_DEFAULT_STENCIL_WRITE_MASK;
    return desc;
}

D3D11_RASTERIZER_DESC BuildD3D11RasterizerDesc(const RasterizerStateKey& key) noexcept {
    D3D11_RASTERIZER_DESC desc{};
    desc.FillMode = (key.fillMode == kD3DFILL_WIREFRAME) ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
    switch (key.cullMode) {
        case kD3DCULL_NONE: desc.CullMode = D3D11_CULL_NONE; break;
        case kD3DCULL_CW:   desc.CullMode = D3D11_CULL_FRONT; break;
        case kD3DCULL_CCW:
        default:            desc.CullMode = D3D11_CULL_BACK; break;
    }
    desc.FrontCounterClockwise = FALSE;
    desc.DepthBias = -static_cast<INT>(key.depthBias) * 8;
    desc.DepthBiasClamp = 0.0f;
    desc.SlopeScaledDepthBias = -static_cast<float>(key.depthBias) * 0.5f;
    desc.DepthClipEnable = (key.depthClipEnable != 0u) ? TRUE : FALSE;
    desc.ScissorEnable = FALSE;
    desc.MultisampleEnable = FALSE;
    desc.AntialiasedLineEnable = FALSE;
    return desc;
}

D3D11_SAMPLER_DESC BuildD3D11SamplerDesc(const SamplerStateKey& key) noexcept {
    D3D11_SAMPLER_DESC desc{};

    const bool magLinear = (key.magFilter == kD3DTFG_LINEAR ||
                            key.magFilter == kD3DTFG_FLATCUBIC ||
                            key.magFilter == kD3DTFG_GAUSSIANCUBIC ||
                            key.magFilter == kD3DTFG_ANISOTROPIC);
    const bool minLinear = (key.minFilter == kD3DTFN_LINEAR ||
                            key.minFilter == kD3DTFN_ANISOTROPIC);
    const bool anisoRequested = (key.minFilter == kD3DTFN_ANISOTROPIC ||
                                 key.magFilter == kD3DTFG_ANISOTROPIC);
    const bool mipNone = (key.mipFilter == kD3DTFP_NONE || key.mipFilter == kD3DTEXF_NONE);
    const bool mipLinear = (key.mipFilter == kD3DTFP_LINEAR);

    const uint32_t aniso = std::clamp<uint32_t>(key.maxAnisotropy, 1u, 16u);
    const bool useAniso = (aniso > 1u) && (anisoRequested || (minLinear && magLinear && !mipNone));

    if (useAniso) {
        desc.Filter = D3D11_FILTER_ANISOTROPIC;
        desc.MaxAnisotropy = aniso;
    } else {
        desc.MaxAnisotropy = 1u;
        if (!minLinear && !magLinear && !mipLinear) {
            desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        } else if (!minLinear && !magLinear && mipLinear) {
            desc.Filter = D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR;
        } else if (!minLinear && magLinear && !mipLinear) {
            desc.Filter = D3D11_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT;
        } else if (!minLinear && magLinear && mipLinear) {
            desc.Filter = D3D11_FILTER_MIN_POINT_MAG_MIP_LINEAR;
        } else if (minLinear && !magLinear && !mipLinear) {
            desc.Filter = D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT;
        } else if (minLinear && !magLinear && mipLinear) {
            desc.Filter = D3D11_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR;
        } else if (minLinear && magLinear && !mipLinear) {
            desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        } else {
            desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        }
    }

    desc.AddressU = MapDx7Address(key.addressU);
    desc.AddressV = MapDx7Address(key.addressV);
    desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;

    const float rawBias = DwordBitsToFloat(key.lodBiasBits);
    desc.MipLODBias = std::isfinite(rawBias) ? std::clamp(rawBias, -15.0f, 15.0f) : 0.0f;
    desc.ComparisonFunc = D3D11_COMPARISON_NEVER;

    // D3DCOLOR ARGB -> RGBA float4 border color.
    desc.BorderColor[0] = static_cast<float>((key.borderColor >> 16) & 0xFFu) / 255.0f;
    desc.BorderColor[1] = static_cast<float>((key.borderColor >> 8) & 0xFFu) / 255.0f;
    desc.BorderColor[2] = static_cast<float>(key.borderColor & 0xFFu) / 255.0f;
    desc.BorderColor[3] = static_cast<float>((key.borderColor >> 24) & 0xFFu) / 255.0f;

    if (mipNone) {
        desc.MinLOD = 0.0f;
        desc.MaxLOD = 0.0f;
    } else {
        desc.MinLOD = static_cast<float>(key.maxMipLevel);
        desc.MaxLOD = D3D11_FLOAT32_MAX;
    }

    return desc;
}

// ---------------------------------------------------------------------------
// D3D11StateCache
// ---------------------------------------------------------------------------

size_t D3D11StateCache::KeyHasher::operator()(const BlendStateKey& k) const noexcept {
    return Fnv1aBytes(&k, sizeof(k));
}

size_t D3D11StateCache::KeyHasher::operator()(const DepthStencilStateKey& k) const noexcept {
    return Fnv1aBytes(&k, sizeof(k));
}

size_t D3D11StateCache::KeyHasher::operator()(const RasterizerStateKey& k) const noexcept {
    return Fnv1aBytes(&k, sizeof(k));
}

size_t D3D11StateCache::KeyHasher::operator()(const SamplerStateKey& k) const noexcept {
    return Fnv1aBytes(&k, sizeof(k));
}

D3D11StateCache::~D3D11StateCache() {
    Reset();
}

void D3D11StateCache::Reset() noexcept {
    const bool hadAny =
        deviceTag_ != nullptr ||
        !blendCache_.empty() ||
        !depthStencilCache_.empty() ||
        !rasterizerCache_.empty() ||
        !samplerCache_.empty();

    ReleaseComMap(blendCache_);
    ReleaseComMap(depthStencilCache_);
    ReleaseComMap(rasterizerCache_);
    ReleaseComMap(samplerCache_);
    deviceTag_ = nullptr;

    if (hadAny) {
        ++resets_;
    }
}

void D3D11StateCache::EnsureDeviceTag(ID3D11Device* device) noexcept {
    if (deviceTag_ != device) {
        if (deviceTag_ != nullptr) {
            Reset();
        }
        deviceTag_ = device;
    }
}

ID3D11BlendState* D3D11StateCache::GetBlendState(ID3D11Device* device, const BlendStateKey& key) {
    if (!device) return nullptr;
    EnsureDeviceTag(device);

    auto it = blendCache_.find(key);
    if (it != blendCache_.end()) {
        ++hits_;
        return it->second;
    }

    const D3D11_BLEND_DESC desc = BuildD3D11BlendDesc(key);
    ID3D11BlendState* state = nullptr;
    const HRESULT hr = device->CreateBlendState(&desc, &state);
    if (FAILED(hr) || !state) {
        BW_LOG_ERROR("D3D11StateCache: CreateBlendState failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return nullptr;
    }
    ++misses_;
    blendCache_.emplace(key, state);
    return state;
}

ID3D11DepthStencilState* D3D11StateCache::GetDepthStencilState(ID3D11Device* device, const DepthStencilStateKey& key) {
    if (!device) return nullptr;
    EnsureDeviceTag(device);

    auto it = depthStencilCache_.find(key);
    if (it != depthStencilCache_.end()) {
        ++hits_;
        return it->second;
    }

    const D3D11_DEPTH_STENCIL_DESC desc = BuildD3D11DepthStencilDesc(key);
    ID3D11DepthStencilState* state = nullptr;
    const HRESULT hr = device->CreateDepthStencilState(&desc, &state);
    if (FAILED(hr) || !state) {
        BW_LOG_ERROR("D3D11StateCache: CreateDepthStencilState failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return nullptr;
    }
    ++misses_;
    depthStencilCache_.emplace(key, state);
    return state;
}

ID3D11RasterizerState* D3D11StateCache::GetRasterizerState(ID3D11Device* device, const RasterizerStateKey& key) {
    if (!device) return nullptr;
    EnsureDeviceTag(device);

    auto it = rasterizerCache_.find(key);
    if (it != rasterizerCache_.end()) {
        ++hits_;
        return it->second;
    }

    const D3D11_RASTERIZER_DESC desc = BuildD3D11RasterizerDesc(key);
    ID3D11RasterizerState* state = nullptr;
    const HRESULT hr = device->CreateRasterizerState(&desc, &state);
    if (FAILED(hr) || !state) {
        BW_LOG_ERROR("D3D11StateCache: CreateRasterizerState failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return nullptr;
    }
    ++misses_;
    rasterizerCache_.emplace(key, state);
    return state;
}

ID3D11SamplerState* D3D11StateCache::GetSamplerState(ID3D11Device* device, const SamplerStateKey& key) {
    if (!device) return nullptr;
    EnsureDeviceTag(device);

    auto it = samplerCache_.find(key);
    if (it != samplerCache_.end()) {
        ++hits_;
        return it->second;
    }

    const D3D11_SAMPLER_DESC desc = BuildD3D11SamplerDesc(key);
    ID3D11SamplerState* state = nullptr;
    const HRESULT hr = device->CreateSamplerState(&desc, &state);
    if (FAILED(hr) || !state) {
        BW_LOG_ERROR("D3D11StateCache: CreateSamplerState failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return nullptr;
    }
    ++misses_;
    samplerCache_.emplace(key, state);
    return state;
}

D3D11StateCacheStats D3D11StateCache::GetStats() const noexcept {
    D3D11StateCacheStats s{};
    s.blendCount = blendCache_.size();
    s.depthStencilCount = depthStencilCache_.size();
    s.rasterizerCount = rasterizerCache_.size();
    s.samplerCount = samplerCache_.size();
    s.hits = hits_;
    s.misses = misses_;
    s.resets = resets_;
    return s;
}

} // namespace bw::dx7
