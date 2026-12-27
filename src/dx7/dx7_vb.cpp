#include "dx7/dx7_vb.h"

#include "dx7/dx7_guids.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bw::dx7 {

namespace {

std::atomic<int64_t> g_liveVertexBufferCount{0};

D3DMATRIX MakeIdentityMatrix() noexcept {
    D3DMATRIX m{};
    m.m[0][0] = 1.0f;
    m.m[1][1] = 1.0f;
    m.m[2][2] = 1.0f;
    m.m[3][3] = 1.0f;
    return m;
}

D3DMATRIX MultiplyMatrix(const D3DMATRIX& a, const D3DMATRIX& b) noexcept {
    D3DMATRIX out{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            out.m[r][c] =
                a.m[r][0] * b.m[0][c] +
                a.m[r][1] * b.m[1][c] +
                a.m[r][2] * b.m[2][c] +
                a.m[r][3] * b.m[3][c];
        }
    }
    return out;
}

float DwordBitsToFloat(DWORD bits) noexcept {
    float val = 0.0f;
    std::memcpy(&val, &bits, sizeof(float));
    return val;
}

D3DCOLORVALUE UnpackD3DColor(DWORD color) noexcept {
    D3DCOLORVALUE c{};
    c.a = static_cast<float>((color >> 24) & 0xFFu) / 255.0f;
    c.r = static_cast<float>((color >> 16) & 0xFFu) / 255.0f;
    c.g = static_cast<float>((color >> 8) & 0xFFu) / 255.0f;
    c.b = static_cast<float>(color & 0xFFu) / 255.0f;
    return c;
}

DWORD PackD3DColor(float r, float g, float b, float a) noexcept {
    auto toByte = [](float v) -> uint32_t {
        const float clamped = std::clamp(v, 0.0f, 1.0f);
        return static_cast<uint32_t>(std::lround(clamped * 255.0f));
    };
    return (toByte(a) << 24) | (toByte(r) << 16) | (toByte(g) << 8) | toByte(b);
}

void NormalizeVec3(float& x, float& y, float& z) noexcept {
    const float lenSq = x * x + y * y + z * z;
    if (lenSq > 1.0e-12f) {
        const float invLen = 1.0f / std::sqrt(lenSq);
        x *= invLen;
        y *= invLen;
        z *= invLen;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// FVF Layout Parser
// ---------------------------------------------------------------------------

FvfLayout DescribeFvf(DWORD fvf) noexcept {
    FvfLayout layout{};

    // Reject reserved bits in the lower 16 bits.
    if ((fvf & (kD3DFVF_RESERVED0 | kD3DFVF_RESERVED1 | 0xF000u)) != 0u) {
        return layout;
    }

    const DWORD posMask = fvf & kD3DFVF_POSITION_MASK;
    uint32_t offset = 0u;
    switch (posMask) {
        case kD3DFVF_XYZ:
            layout.isTransformed = false;
            layout.blendWeightCount = 0u;
            offset = 12u;
            break;
        case kD3DFVF_XYZRHW:
            layout.isTransformed = true;
            layout.blendWeightCount = 0u;
            offset = 16u;
            break;
        case kD3DFVF_XYZB1:
            layout.blendWeightCount = 1u;
            offset = 16u;
            break;
        case kD3DFVF_XYZB2:
            layout.blendWeightCount = 2u;
            offset = 20u;
            break;
        case kD3DFVF_XYZB3:
            layout.blendWeightCount = 3u;
            offset = 24u;
            break;
        case kD3DFVF_XYZB4:
            layout.blendWeightCount = 4u;
            offset = 28u;
            break;
        case kD3DFVF_XYZB5:
            layout.blendWeightCount = 5u;
            offset = 32u;
            break;
        default:
            return layout;
    }

    layout.positionOffset = 0u;

    if ((fvf & kD3DFVF_NORMAL) != 0u) {
        if (layout.isTransformed) {
            return layout; // XYZRHW cannot combine with NORMAL in Direct3D 7.
        }
        layout.hasNormal = true;
        layout.normalOffset = offset;
        offset += 12u;
    }

    if ((fvf & kD3DFVF_DIFFUSE) != 0u) {
        layout.hasDiffuse = true;
        layout.diffuseOffset = offset;
        offset += 4u;
    }

    if ((fvf & kD3DFVF_SPECULAR) != 0u) {
        layout.hasSpecular = true;
        layout.specularOffset = offset;
        offset += 4u;
    }

    const uint32_t texCount = (fvf & kD3DFVF_TEXCOUNT_MASK) >> kD3DFVF_TEXCOUNT_SHIFT;
    if (texCount > 8u) {
        return layout;
    }

    layout.texCoordCount = texCount;
    for (uint32_t i = 0; i < texCount; ++i) {
        const uint32_t fmtCode = (fvf >> (16u + i * 2u)) & 0x3u;
        uint32_t floats = 2u;
        switch (fmtCode) {
            case 0u: floats = 2u; break; // D3DFVF_TEXTUREFORMAT2
            case 1u: floats = 3u; break; // D3DFVF_TEXTUREFORMAT3
            case 2u: floats = 4u; break; // D3DFVF_TEXTUREFORMAT4
            case 3u: floats = 1u; break; // D3DFVF_TEXTUREFORMAT1
            default: floats = 2u; break;
        }
        layout.texCoordFloats[i] = floats;
        layout.texCoordOffset[i] = offset;
        offset += floats * 4u;
    }

    layout.stride = offset;
    layout.valid = (offset > 0u);
    return layout;
}

uint32_t ComputeFvfStride(DWORD fvf) noexcept {
    const FvfLayout layout = DescribeFvf(fvf);
    return layout.valid ? layout.stride : 0u;
}

// ---------------------------------------------------------------------------
// Dx7VertexBuffer Lifecycle
// ---------------------------------------------------------------------------

int64_t Dx7VertexBuffer::GetLiveVertexBufferCount() noexcept {
    return g_liveVertexBufferCount.load(std::memory_order_acquire);
}

Dx7VertexBuffer* Dx7VertexBuffer::FromInterface(IDirect3DVertexBuffer7* iface) noexcept {
    if (!iface) return nullptr;
    return dynamic_cast<Dx7VertexBuffer*>(iface);
}

HRESULT Dx7VertexBuffer::Create(const D3DVERTEXBUFFERDESC& desc, Dx7VertexBuffer** outVb) {
    if (!outVb) {
        return kDDERR_INVALIDPARAMS;
    }
    *outVb = nullptr;

    if (desc.dwSize != sizeof(D3DVERTEXBUFFERDESC) || desc.dwNumVertices == 0u) {
        return kDDERR_INVALIDPARAMS;
    }

    const FvfLayout layout = DescribeFvf(desc.dwFVF);
    if (!layout.valid) {
        return kD3DERR_INVALIDVERTEXTYPE;
    }

    const uint64_t totalBytes = static_cast<uint64_t>(desc.dwNumVertices) * layout.stride;
    if (totalBytes == 0u || totalBytes > (256ull * 1024ull * 1024ull)) {
        return kDDERR_OUTOFMEMORY;
    }

    *outVb = new Dx7VertexBuffer(desc.dwCaps, desc.dwFVF, desc.dwNumVertices, layout);
    return kD3D_OK;
}

Dx7VertexBuffer::Dx7VertexBuffer(DWORD caps, DWORD fvf, DWORD numVertices, const FvfLayout& layout)
    : caps_(caps),
      fvf_(fvf),
      numVertices_(numVertices),
      layout_(layout),
      data_(static_cast<size_t>(numVertices) * layout.stride, 0u) {
    g_liveVertexBufferCount.fetch_add(1, std::memory_order_relaxed);
}

Dx7VertexBuffer::~Dx7VertexBuffer() {
    ClearProcessVerticesLink();
    g_liveVertexBufferCount.fetch_sub(1, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// Thread-Safe Helpers
// ---------------------------------------------------------------------------

bool Dx7VertexBuffer::CopyVerticesSnapshot(std::vector<uint8_t>& outBytes, uint64_t& outDirtyGen) const {
    const DWORD tid = GetCurrentThreadId();
    std::unique_lock<std::mutex> lock(mutex_);
    lockCv_.wait(lock, [this, tid]() { return !(locked_ && lockOwnerThreadId_ != tid); });
    outBytes = data_;
    outDirtyGen = dirtyGen_.load(std::memory_order_acquire);
    return true;
}

bool Dx7VertexBuffer::AcquireProcessVerticesLink(ProcessVerticesLink& outLink) const {
    outLink = ProcessVerticesLink{};

    ProcessVerticesLink copy{};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!hasPvLink_ || pvLink_.srcVb == nullptr) {
            return false;
        }
        copy = pvLink_;
        copy.srcVb->AddRef();
    }

    if (copy.srcVb->GetDirtyGeneration() != copy.srcGen) {
        copy.srcVb->Release();
        return false;
    }

    outLink = copy;
    return true;
}

void Dx7VertexBuffer::ClearProcessVerticesLink() {
    Dx7VertexBuffer* oldSrc = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        oldSrc = pvLink_.srcVb;
        pvLink_ = ProcessVerticesLink{};
        hasPvLink_ = false;
    }
    if (oldSrc) {
        oldSrc->Release();
    }
}

// ---------------------------------------------------------------------------
// IUnknown
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7VertexBuffer::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    *ppvObject = nullptr;
    if (GuidEquals(riid, kIID_IUnknown) || GuidEquals(riid, kIID_IDirect3DVertexBuffer7)) {
        *ppvObject = static_cast<IDirect3DVertexBuffer7*>(this);
        AddRef();
        return kD3D_OK;
    }
    return kDDERR_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE Dx7VertexBuffer::AddRef() {
    return static_cast<ULONG>(refCount_.fetch_add(1, std::memory_order_relaxed) + 1);
}

ULONG STDMETHODCALLTYPE Dx7VertexBuffer::Release() {
    const LONG remaining = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (remaining == 0) {
        delete this;
    }
    return static_cast<ULONG>(remaining);
}

// ---------------------------------------------------------------------------
// IDirect3DVertexBuffer7
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7VertexBuffer::Lock(DWORD dwFlags, LPVOID* lplpData, LPDWORD lpdwSize) {
    if (!lplpData) {
        return kDDERR_INVALIDPARAMS;
    }
    *lplpData = nullptr;

    const bool waitFlag = (dwFlags & kDDLOCK_WAIT) != 0u;
    const bool readOnly = (dwFlags & kDDLOCK_READONLY) != 0u;
    const DWORD tid = GetCurrentThreadId();

    Dx7VertexBuffer* oldPvSrc = nullptr;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (locked_ && lockOwnerThreadId_ != tid) {
            if (!waitFlag) {
                return kD3DERR_VERTEXBUFFERLOCKED;
            }
            lockCv_.wait(lock, [this, tid]() { return !locked_ || lockOwnerThreadId_ == tid; });
        }

        if (locked_ && lockOwnerThreadId_ == tid) {
            // Same-thread re-entrant Lock (matches retail D3D7 CPU-backed VB behavior,
            // e.g. CDXFXParticleSystem::Render leaving dst locked READONLY across frames).
            if (!readOnly) {
                lockReadOnly_ = false;
            }
        } else {
            locked_ = true;
            lockReadOnly_ = readOnly;
            lockOwnerThreadId_ = tid;
        }

        // Direct CPU mutation invalidates any previously recorded ProcessVertices source link.
        if (!readOnly && hasPvLink_) {
            oldPvSrc = pvLink_.srcVb;
            pvLink_ = ProcessVerticesLink{};
            hasPvLink_ = false;
        }

        *lplpData = data_.data();
        if (lpdwSize != nullptr) {
            *lpdwSize = static_cast<DWORD>(data_.size());
        }
    }

    if (oldPvSrc) {
        oldPvSrc->Release();
    }
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7VertexBuffer::Unlock() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!locked_) {
            // Idempotent no-op when already unlocked (retail CDXFXParticleSystem::Render
            // at 0x650AF0 mistakenly unlocks src twice instead of unlocking dst).
            return kD3D_OK;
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
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7VertexBuffer::ProcessVertices(
    DWORD dwVertexOp,
    DWORD dwDestIndex,
    DWORD dwCount,
    IDirect3DVertexBuffer7* lpSrcBuffer,
    DWORD dwSrcIndex,
    IDirect3DDevice7* lpD3DDevice,
    DWORD dwFlags
) {
    if (!lpSrcBuffer || !lpD3DDevice) {
        return kDDERR_INVALIDPARAMS;
    }
    if ((dwVertexOp & kD3DVOP_TRANSFORM) == 0u) {
        return kDDERR_INVALIDPARAMS;
    }

    Dx7VertexBuffer* src = FromInterface(lpSrcBuffer);
    if (!src || src == this) {
        return kDDERR_INVALIDPARAMS;
    }

    if (!layout_.isTransformed || src->layout_.isTransformed) {
        return kD3DERR_INVALIDVERTEXTYPE;
    }

    if (dwSrcIndex > src->numVertices_ || dwCount > (src->numVertices_ - dwSrcIndex) ||
        dwDestIndex > numVertices_ || dwCount > (numVertices_ - dwDestIndex)) {
        return kDDERR_INVALIDPARAMS;
    }

    if (dwCount == 0u) {
        return kD3D_OK;
    }

    // Step 1: Query transforms, viewport, render states, material, and enabled lights
    // strictly through the public IDirect3DDevice7 COM interface (no VB mutex held).
    D3DMATRIX world = MakeIdentityMatrix();
    D3DMATRIX view = MakeIdentityMatrix();
    D3DMATRIX proj = MakeIdentityMatrix();
    lpD3DDevice->GetTransform(kD3DTRANSFORMSTATE_WORLD, &world);
    lpD3DDevice->GetTransform(kD3DTRANSFORMSTATE_VIEW, &view);
    lpD3DDevice->GetTransform(kD3DTRANSFORMSTATE_PROJECTION, &proj);

    D3DVIEWPORT7 vp{};
    vp.dwX = 0u;
    vp.dwY = 0u;
    vp.dwWidth = 800u;
    vp.dwHeight = 600u;
    vp.dvMinZ = 0.0f;
    vp.dvMaxZ = 1.0f;
    lpD3DDevice->GetViewport(&vp);

    const bool doLightOp = (dwVertexOp & kD3DVOP_LIGHT) != 0u;
    const bool copyExtraData = (dwFlags & kD3DPV_DONOTCOPYDATA) == 0u;

    DWORD rsLighting = TRUE;
    DWORD rsAmbient = 0x00000000u;
    DWORD rsNormalizeNormals = FALSE;
    DWORD rsColorVertex = TRUE;
    DWORD rsDiffuseSrc = kD3DMCS_COLOR1;
    DWORD rsAmbientSrc = kD3DMCS_MATERIAL;
    DWORD rsEmissiveSrc = kD3DMCS_MATERIAL;
    DWORD rsSpecularSrc = kD3DMCS_COLOR2;
    DWORD rsFogEnable = FALSE;
    DWORD rsFogVertexMode = kD3DFOG_NONE;
    DWORD rsFogStartBits = 0x00000000u;
    DWORD rsFogEndBits = 0x3F800000u;
    DWORD rsFogDensityBits = 0x3F800000u;
    DWORD rsRangeFog = FALSE;

    auto queryRs = [lpD3DDevice](DWORD state, DWORD& outVal) {
        DWORD tmp = outVal;
        if (SUCCEEDED(lpD3DDevice->GetRenderState(state, &tmp))) {
            outVal = tmp;
        }
    };

    queryRs(kD3DRENDERSTATE_LIGHTING, rsLighting);
    queryRs(kD3DRENDERSTATE_AMBIENT, rsAmbient);
    queryRs(kD3DRENDERSTATE_NORMALIZENORMALS, rsNormalizeNormals);
    queryRs(kD3DRENDERSTATE_COLORVERTEX, rsColorVertex);
    queryRs(kD3DRENDERSTATE_DIFFUSEMATERIALSOURCE, rsDiffuseSrc);
    queryRs(kD3DRENDERSTATE_AMBIENTMATERIALSOURCE, rsAmbientSrc);
    queryRs(kD3DRENDERSTATE_EMISSIVEMATERIALSOURCE, rsEmissiveSrc);
    queryRs(kD3DRENDERSTATE_SPECULARMATERIALSOURCE, rsSpecularSrc);
    queryRs(kD3DRENDERSTATE_FOGENABLE, rsFogEnable);
    queryRs(kD3DRENDERSTATE_FOGVERTEXMODE, rsFogVertexMode);
    queryRs(kD3DRENDERSTATE_FOGSTART, rsFogStartBits);
    queryRs(kD3DRENDERSTATE_FOGEND, rsFogEndBits);
    queryRs(kD3DRENDERSTATE_FOGDENSITY, rsFogDensityBits);
    queryRs(kD3DRENDERSTATE_RANGEFOGENABLE, rsRangeFog);

    const float fogStart = DwordBitsToFloat(rsFogStartBits);
    const float fogEnd = DwordBitsToFloat(rsFogEndBits);
    const float fogDensity = DwordBitsToFloat(rsFogDensityBits);

    D3DMATERIAL7 mat{};
    mat.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
    mat.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
    mat.specular = {0.0f, 0.0f, 0.0f, 0.0f};
    mat.emissive = {0.0f, 0.0f, 0.0f, 0.0f};
    mat.power = 0.0f;
    {
        D3DMATERIAL7 queriedMat{};
        if (SUCCEEDED(lpD3DDevice->GetMaterial(&queriedMat))) {
            mat = queriedMat;
        }
    }

    struct PreparedLight {
        DWORD type = 0;
        D3DCOLORVALUE diffuse{};
        D3DCOLORVALUE ambient{};
        D3DVECTOR pos{};
        D3DVECTOR toLightDir{}; // Normalized unit vector pointing toward directional light
        float range = 0.0f;
        float atten0 = 1.0f;
        float atten1 = 0.0f;
        float atten2 = 0.0f;
    };

    uint8_t snapLightSetMask = 0u;
    uint8_t snapLightEnabledMask = 0u;
    D3DLIGHT7 snapLights[8]{};
    if (doLightOp) {
        for (DWORD i = 0; i < 8u; ++i) {
            BOOL enabled = FALSE;
            if (SUCCEEDED(lpD3DDevice->GetLightEnable(i, &enabled)) && enabled != FALSE) {
                snapLightEnabledMask |= static_cast<uint8_t>(1u << i);
            }
            D3DLIGHT7 light{};
            if (SUCCEEDED(lpD3DDevice->GetLight(i, &light))) {
                snapLightSetMask |= static_cast<uint8_t>(1u << i);
                snapLights[i] = light;
            }
        }
    }

    std::vector<PreparedLight> activeLights;
    const bool applyLighting = doLightOp && (rsLighting != 0u);
    if (applyLighting && layout_.hasDiffuse) {
        activeLights.reserve(8);
        for (DWORD i = 0; i < 8u; ++i) {
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            if ((snapLightEnabledMask & bit) == 0u || (snapLightSetMask & bit) == 0u) {
                continue;
            }
            const D3DLIGHT7& light = snapLights[i];
            PreparedLight pl{};
            pl.type = light.dltType;
            pl.diffuse = light.dcvDiffuse;
            pl.ambient = light.dcvAmbient;
            pl.pos = light.dvPosition;
            pl.range = light.dvRange;
            pl.atten0 = light.dvAttenuation0;
            pl.atten1 = light.dvAttenuation1;
            pl.atten2 = light.dvAttenuation2;

            float dx = -light.dvDirection.x;
            float dy = -light.dvDirection.y;
            float dz = -light.dvDirection.z;
            NormalizeVec3(dx, dy, dz);
            pl.toLightDir = {dx, dy, dz};
            activeLights.push_back(pl);
        }
    }

    // Step 2: Snapshot source vertices under src->mutex_ only (never nest two VB mutexes).
    // Allow reading when locked by the SAME thread (matching CopyVerticesSnapshot()),
    // while still rejecting cross-thread lock contention with D3DERR_VERTEXBUFFERLOCKED.
    const DWORD tid = GetCurrentThreadId();
    const uint32_t srcStride = src->layout_.stride;
    std::vector<uint8_t> srcSlice(static_cast<size_t>(dwCount) * srcStride);
    uint64_t srcGen = 0u;
    bool srcLockedWritable = false;
    {
        std::lock_guard<std::mutex> srcLock(src->mutex_);
        if (src->locked_ && src->lockOwnerThreadId_ != tid) {
            return kD3DERR_VERTEXBUFFERLOCKED;
        }
        srcLockedWritable = src->locked_ && !src->lockReadOnly_;
        const size_t srcByteOffset = static_cast<size_t>(dwSrcIndex) * srcStride;
        std::memcpy(srcSlice.data(), src->data_.data() + srcByteOffset, srcSlice.size());
        srcGen = src->dirtyGen_.load(std::memory_order_acquire);
    }

    // Step 3: Transform, light, fog, and copy texcoords into a local output slice.
    const uint32_t dstStride = layout_.stride;
    std::vector<uint8_t> dstSlice(static_cast<size_t>(dwCount) * dstStride, 0u);

    const D3DMATRIX worldView = MultiplyMatrix(world, view);
    const D3DMATRIX wvp = MultiplyMatrix(worldView, proj);
    const D3DCOLORVALUE globalAmbient = UnpackD3DColor(rsAmbient);
    const bool computeVertexFog = (rsFogEnable != 0u) && (rsFogVertexMode != kD3DFOG_NONE);
    const uint32_t copyTexCount = copyExtraData
        ? std::min(src->layout_.texCoordCount, layout_.texCoordCount)
        : 0u;

    for (DWORD i = 0; i < dwCount; ++i) {
        const uint8_t* sv = srcSlice.data() + static_cast<size_t>(i) * srcStride;
        uint8_t* dv = dstSlice.data() + static_cast<size_t>(i) * dstStride;

        float x = 0.0f, y = 0.0f, z = 0.0f;
        std::memcpy(&x, sv + src->layout_.positionOffset + 0u, sizeof(float));
        std::memcpy(&y, sv + src->layout_.positionOffset + 4u, sizeof(float));
        std::memcpy(&z, sv + src->layout_.positionOffset + 8u, sizeof(float));

        // Clip-space projection (row-vector Direct3D convention: v * WVP).
        const float cx = x * wvp.m[0][0] + y * wvp.m[1][0] + z * wvp.m[2][0] + wvp.m[3][0];
        const float cy = x * wvp.m[0][1] + y * wvp.m[1][1] + z * wvp.m[2][1] + wvp.m[3][1];
        const float cz = x * wvp.m[0][2] + y * wvp.m[1][2] + z * wvp.m[2][2] + wvp.m[3][2];
        const float cw = x * wvp.m[0][3] + y * wvp.m[1][3] + z * wvp.m[2][3] + wvp.m[3][3];

        const float rhw = (std::fabs(cw) > 1.0e-7f) ? (1.0f / cw) : 1.0f;
        const float ndcX = cx * rhw;
        const float ndcY = cy * rhw;
        const float ndcZ = cz * rhw;

        const float sx = static_cast<float>(vp.dwX) + (ndcX + 1.0f) * 0.5f * static_cast<float>(vp.dwWidth);
        const float sy = static_cast<float>(vp.dwY) + (1.0f - ndcY) * 0.5f * static_cast<float>(vp.dwHeight);
        const float sz = vp.dvMinZ + ndcZ * (vp.dvMaxZ - vp.dvMinZ);

        std::memcpy(dv + layout_.positionOffset + 0u, &sx, sizeof(float));
        std::memcpy(dv + layout_.positionOffset + 4u, &sy, sizeof(float));
        std::memcpy(dv + layout_.positionOffset + 8u, &sz, sizeof(float));
        std::memcpy(dv + layout_.positionOffset + 12u, &rhw, sizeof(float));

        // Diffuse lighting / passthrough.
        if (layout_.hasDiffuse) {
            DWORD srcDiffuse = 0xFFFFFFFFu;
            if (src->layout_.hasDiffuse) {
                std::memcpy(&srcDiffuse, sv + src->layout_.diffuseOffset, sizeof(DWORD));
            }

            DWORD outDiffuse = srcDiffuse;
            if (applyLighting) {
                const bool useVertexColor = (rsColorVertex != 0u) && src->layout_.hasDiffuse;
                const D3DCOLORVALUE vCol = UnpackD3DColor(srcDiffuse);
                const D3DCOLORVALUE matDiff = (useVertexColor && rsDiffuseSrc == kD3DMCS_COLOR1) ? vCol : mat.diffuse;
                const D3DCOLORVALUE matAmb = (useVertexColor && rsAmbientSrc == kD3DMCS_COLOR1) ? vCol : mat.ambient;
                const D3DCOLORVALUE matEmis = (useVertexColor && rsEmissiveSrc == kD3DMCS_COLOR1) ? vCol : mat.emissive;

                float wx = x * world.m[0][0] + y * world.m[1][0] + z * world.m[2][0] + world.m[3][0];
                float wy = x * world.m[0][1] + y * world.m[1][1] + z * world.m[2][1] + world.m[3][1];
                float wz = x * world.m[0][2] + y * world.m[1][2] + z * world.m[2][2] + world.m[3][2];

                float wnx = 0.0f, wny = 0.0f, wnz = 0.0f;
                if (src->layout_.hasNormal) {
                    float nx = 0.0f, ny = 0.0f, nz = 0.0f;
                    std::memcpy(&nx, sv + src->layout_.normalOffset + 0u, sizeof(float));
                    std::memcpy(&ny, sv + src->layout_.normalOffset + 4u, sizeof(float));
                    std::memcpy(&nz, sv + src->layout_.normalOffset + 8u, sizeof(float));
                    wnx = nx * world.m[0][0] + ny * world.m[1][0] + nz * world.m[2][0];
                    wny = nx * world.m[0][1] + ny * world.m[1][1] + nz * world.m[2][1];
                    wnz = nx * world.m[0][2] + ny * world.m[1][2] + nz * world.m[2][2];
                    if (rsNormalizeNormals != 0u) {
                        NormalizeVec3(wnx, wny, wnz);
                    }
                }

                float r = matEmis.r + matAmb.r * globalAmbient.r;
                float g = matEmis.g + matAmb.g * globalAmbient.g;
                float b = matEmis.b + matAmb.b * globalAmbient.b;
                const float a = matDiff.a;

                for (const PreparedLight& pl : activeLights) {
                    if (pl.type == kD3DLIGHT_DIRECTIONAL) {
                        const float ndotl = src->layout_.hasNormal
                            ? std::max(0.0f, wnx * pl.toLightDir.x + wny * pl.toLightDir.y + wnz * pl.toLightDir.z)
                            : 0.0f;
                        r += matAmb.r * pl.ambient.r + matDiff.r * pl.diffuse.r * ndotl;
                        g += matAmb.g * pl.ambient.g + matDiff.g * pl.diffuse.g * ndotl;
                        b += matAmb.b * pl.ambient.b + matDiff.b * pl.diffuse.b * ndotl;
                    } else if (pl.type == kD3DLIGHT_POINT || pl.type == kD3DLIGHT_SPOT) {
                        const float dx = pl.pos.x - wx;
                        const float dy = pl.pos.y - wy;
                        const float dz = pl.pos.z - wz;
                        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                        if (dist > 1.0e-6f && (pl.range <= 0.0f || dist <= pl.range)) {
                            const float invDist = 1.0f / dist;
                            const float denom = pl.atten0 + pl.atten1 * dist + pl.atten2 * dist * dist;
                            const float atten = (denom > 1.0e-6f) ? (1.0f / denom) : 1.0f;
                            const float ndotl = src->layout_.hasNormal
                                ? std::max(0.0f, (wnx * dx + wny * dy + wnz * dz) * invDist)
                                : 0.0f;
                            r += atten * (matAmb.r * pl.ambient.r + matDiff.r * pl.diffuse.r * ndotl);
                            g += atten * (matAmb.g * pl.ambient.g + matDiff.g * pl.diffuse.g * ndotl);
                            b += atten * (matAmb.b * pl.ambient.b + matDiff.b * pl.diffuse.b * ndotl);
                        }
                    }
                }

                outDiffuse = PackD3DColor(r, g, b, a);
            } else if (!copyExtraData) {
                outDiffuse = 0xFFFFFFFFu;
            }

            std::memcpy(dv + layout_.diffuseOffset, &outDiffuse, sizeof(DWORD));
        }

        // Specular + vertex fog alpha (Direct3D 7 stores fog factor in SPECULAR[31:24]).
        if (layout_.hasSpecular) {
            DWORD specRgb = 0x00000000u;
            if (copyExtraData && src->layout_.hasSpecular) {
                DWORD srcSpec = 0u;
                std::memcpy(&srcSpec, sv + src->layout_.specularOffset, sizeof(DWORD));
                specRgb = srcSpec & 0x00FFFFFFu;
            }

            uint32_t fogAlpha = 0xFFu;
            if (computeVertexFog) {
                const float vx = x * worldView.m[0][0] + y * worldView.m[1][0] + z * worldView.m[2][0] + worldView.m[3][0];
                const float vy = x * worldView.m[0][1] + y * worldView.m[1][1] + z * worldView.m[2][1] + worldView.m[3][1];
                const float vz = x * worldView.m[0][2] + y * worldView.m[1][2] + z * worldView.m[2][2] + worldView.m[3][2];
                const float d = (rsRangeFog != 0u)
                    ? std::sqrt(vx * vx + vy * vy + vz * vz)
                    : std::fabs(vz);

                float f = 1.0f;
                if (rsFogVertexMode == kD3DFOG_LINEAR) {
                    const float span = fogEnd - fogStart;
                    f = (std::fabs(span) > 1.0e-6f) ? ((fogEnd - d) / span) : 0.0f;
                } else if (rsFogVertexMode == kD3DFOG_EXP) {
                    f = std::exp(-fogDensity * d);
                } else if (rsFogVertexMode == kD3DFOG_EXP2) {
                    const float fd = fogDensity * d;
                    f = std::exp(-(fd * fd));
                }
                f = std::clamp(f, 0.0f, 1.0f);
                fogAlpha = static_cast<uint32_t>(std::lround(f * 255.0f));
            }

            const DWORD outSpec = (fogAlpha << 24) | specRgb;
            std::memcpy(dv + layout_.specularOffset, &outSpec, sizeof(DWORD));
        }

        // Copy texture coordinate stages.
        for (uint32_t t = 0; t < copyTexCount; ++t) {
            const uint32_t floatsToCopy = std::min(src->layout_.texCoordFloats[t], layout_.texCoordFloats[t]);
            std::memcpy(
                dv + layout_.texCoordOffset[t],
                sv + src->layout_.texCoordOffset[t],
                static_cast<size_t>(floatsToCopy) * sizeof(float)
            );
        }
    }

    // Step 4: Commit transformed vertices and update/invalidate ProcessVerticesLink under this->mutex_.
    // Allow writing when locked by the SAME thread (e.g. CDXFXParticleSystem::Render leaked
    // READONLY dst lock), while still rejecting cross-thread locks with D3DERR_VERTEXBUFFERLOCKED.
    Dx7VertexBuffer* oldSrc = nullptr;
    {
        std::lock_guard<std::mutex> dstLock(mutex_);
        if (locked_ && lockOwnerThreadId_ != tid) {
            return kD3DERR_VERTEXBUFFERLOCKED;
        }

        const size_t dstByteOffset = static_cast<size_t>(dwDestIndex) * dstStride;
        std::memcpy(data_.data() + dstByteOffset, dstSlice.data(), dstSlice.size());

        oldSrc = pvLink_.srcVb;
        const bool dstLockedWritable = locked_ && !lockReadOnly_;
        if (!dstLockedWritable && !srcLockedWritable) {
            src->AddRef();
            pvLink_.srcVb = src;
            pvLink_.srcStartIndex = dwSrcIndex;
            pvLink_.destStartIndex = dwDestIndex;
            pvLink_.vertexCount = dwCount;
            pvLink_.srcGen = srcGen;
            pvLink_.world = world;
            pvLink_.view = view;
            pvLink_.proj = proj;
            pvLink_.vertexOp = dwVertexOp;
            pvLink_.hasLightingSnapshot = doLightOp;
            if (doLightOp) {
                pvLink_.lightingEnable = rsLighting;
                pvLink_.normalizeNormals = rsNormalizeNormals;
                pvLink_.colorVertex = rsColorVertex;
                pvLink_.diffuseMaterialSource = rsDiffuseSrc;
                pvLink_.ambientMaterialSource = rsAmbientSrc;
                pvLink_.emissiveMaterialSource = rsEmissiveSrc;
                pvLink_.specularMaterialSource = rsSpecularSrc;
                pvLink_.ambient = rsAmbient;
                pvLink_.material = mat;
                pvLink_.lightSetMask = snapLightSetMask;
                pvLink_.lightEnabledMask = snapLightEnabledMask;
                std::memcpy(pvLink_.lights, snapLights, sizeof(snapLights));
            } else {
                pvLink_.lightingEnable = FALSE;
                pvLink_.normalizeNormals = FALSE;
                pvLink_.colorVertex = TRUE;
                pvLink_.diffuseMaterialSource = kD3DMCS_COLOR1;
                pvLink_.ambientMaterialSource = kD3DMCS_MATERIAL;
                pvLink_.emissiveMaterialSource = kD3DMCS_MATERIAL;
                pvLink_.specularMaterialSource = kD3DMCS_COLOR2;
                pvLink_.ambient = 0x00000000u;
                pvLink_.material = D3DMATERIAL7{};
                pvLink_.lightSetMask = 0u;
                pvLink_.lightEnabledMask = 0u;
                std::memset(pvLink_.lights, 0, sizeof(pvLink_.lights));
            }
            hasPvLink_ = true;
        } else {
            pvLink_ = ProcessVerticesLink{};
            hasPvLink_ = false;
        }

        dirtyGen_.fetch_add(1, std::memory_order_release);
    }

    if (oldSrc) {
        oldSrc->Release();
    }
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7VertexBuffer::GetVertexBufferDesc(D3DVERTEXBUFFERDESC* lpVBDesc) {
    if (!lpVBDesc) {
        return kDDERR_INVALIDPARAMS;
    }
    lpVBDesc->dwSize = sizeof(D3DVERTEXBUFFERDESC);
    lpVBDesc->dwCaps = caps_;
    lpVBDesc->dwFVF = fvf_;
    lpVBDesc->dwNumVertices = numVertices_;
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7VertexBuffer::Optimize(IDirect3DDevice7*, DWORD) {
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7VertexBuffer::ProcessVerticesStrided(
    DWORD,
    DWORD,
    DWORD,
    D3DDRAWPRIMITIVESTRIDEDDATA*,
    DWORD,
    IDirect3DDevice7*,
    DWORD
) {
    return kDDERR_UNSUPPORTED;
}

} // namespace bw::dx7
