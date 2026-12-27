#pragma once

#include "dx7/dx7_abi.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <vector>

namespace bw::dx7 {

// Parsed Direct3D 7 Flexible Vertex Format (FVF) byte layout.
struct FvfLayout {
    bool valid = false;
    bool isTransformed = false;
    bool hasNormal = false;
    bool hasDiffuse = false;
    bool hasSpecular = false;
    uint32_t blendWeightCount = 0;
    uint32_t texCoordCount = 0;
    uint32_t texCoordFloats[8]{};
    uint32_t positionOffset = 0;
    uint32_t normalOffset = 0;
    uint32_t diffuseOffset = 0;
    uint32_t specularOffset = 0;
    uint32_t texCoordOffset[8]{};
    uint32_t stride = 0;
};

FvfLayout DescribeFvf(DWORD fvf) noexcept;
uint32_t ComputeFvfStride(DWORD fvf) noexcept;

class Dx7VertexBuffer;

// World-space source vertex buffer link recorded by ProcessVertices (notably Terrain 0x252 -> 0x2C4)
// so the D3D11 renderer can draw directly from world-space XYZ + NORMAL vertices while CPU storage
// in dstVB remains populated and coherent.
struct ProcessVerticesLink {
    Dx7VertexBuffer* srcVb = nullptr; // AddRef'd while stored or returned via AcquireProcessVerticesLink
    DWORD srcStartIndex = 0;
    DWORD destStartIndex = 0;
    DWORD vertexCount = 0;
    uint64_t srcGen = 0;
    D3DMATRIX world{};
    D3DMATRIX view{};
    D3DMATRIX proj{};
    DWORD vertexOp = 0;

    // Lighting-relevant device state snapshotted at ProcessVertices time when D3DVOP_LIGHT is set,
    // so an intervening ApplyStateBlock before DrawIndexedPrimitiveVB never corrupts terrain lighting.
    bool hasLightingSnapshot = false;
    DWORD lightingEnable = FALSE;
    DWORD normalizeNormals = FALSE;
    DWORD colorVertex = TRUE;
    DWORD diffuseMaterialSource = kD3DMCS_COLOR1;
    DWORD ambientMaterialSource = kD3DMCS_MATERIAL;
    DWORD emissiveMaterialSource = kD3DMCS_MATERIAL;
    DWORD specularMaterialSource = kD3DMCS_COLOR2;
    DWORD ambient = 0x00000000u;
    D3DMATERIAL7 material{};
    uint8_t lightSetMask = 0u;
    uint8_t lightEnabledMask = 0u;
    D3DLIGHT7 lights[8]{};
};

// Thread-safe CPU-backed IDirect3DVertexBuffer7 supporting all 11 observed soa.exe FVFs,
// Lock/Unlock dirty tracking, and dual ProcessVertices paths (Terrain 0x252->0x2C4 and DXFX 0x002->0x084).
class Dx7VertexBuffer final : public IDirect3DVertexBuffer7 {
public:
    static HRESULT Create(const D3DVERTEXBUFFERDESC& desc, Dx7VertexBuffer** outVb);
    static Dx7VertexBuffer* FromInterface(IDirect3DVertexBuffer7* iface) noexcept;
    static int64_t GetLiveVertexBufferCount() noexcept;

    DWORD GetFvf() const noexcept { return fvf_; }
    DWORD GetCaps() const noexcept { return caps_; }
    DWORD GetNumVertices() const noexcept { return numVertices_; }
    uint32_t GetStride() const noexcept { return layout_.stride; }
    const FvfLayout& GetLayout() const noexcept { return layout_; }
    uint64_t GetDirtyGeneration() const noexcept { return dirtyGen_.load(std::memory_order_acquire); }

    // Thread-safe CPU vertex data snapshot for render-thread upload.
    bool CopyVerticesSnapshot(std::vector<uint8_t>& outBytes, uint64_t& outDirtyGen) const;

    // Returns true and populates outLink (with an AddRef'd srcVb that the caller MUST Release)
    // when a valid ProcessVertices link exists and srcVb has not been mutated since capture.
    bool AcquireProcessVerticesLink(ProcessVerticesLink& outLink) const;
    void ClearProcessVerticesLink();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirect3DVertexBuffer7
    HRESULT STDMETHODCALLTYPE Lock(DWORD dwFlags, LPVOID* lplpData, LPDWORD lpdwSize) override;
    HRESULT STDMETHODCALLTYPE Unlock() override;
    HRESULT STDMETHODCALLTYPE ProcessVertices(
        DWORD dwVertexOp,
        DWORD dwDestIndex,
        DWORD dwCount,
        IDirect3DVertexBuffer7* lpSrcBuffer,
        DWORD dwSrcIndex,
        IDirect3DDevice7* lpD3DDevice,
        DWORD dwFlags
    ) override;
    HRESULT STDMETHODCALLTYPE GetVertexBufferDesc(D3DVERTEXBUFFERDESC* lpVBDesc) override;
    HRESULT STDMETHODCALLTYPE Optimize(IDirect3DDevice7* lpD3DDevice, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE ProcessVerticesStrided(
        DWORD dwVertexOp,
        DWORD dwDestIndex,
        DWORD dwCount,
        D3DDRAWPRIMITIVESTRIDEDDATA* lpVertexArray,
        DWORD dwSrcIndex,
        IDirect3DDevice7* lpD3DDevice,
        DWORD dwFlags
    ) override;

private:
    Dx7VertexBuffer(DWORD caps, DWORD fvf, DWORD numVertices, const FvfLayout& layout);
    ~Dx7VertexBuffer();

    std::atomic<LONG> refCount_{1};

    DWORD caps_ = 0;
    DWORD fvf_ = 0;
    DWORD numVertices_ = 0;
    FvfLayout layout_{};

    mutable std::mutex mutex_;
    mutable std::condition_variable lockCv_;

    std::vector<uint8_t> data_;
    std::atomic<uint64_t> dirtyGen_{1};

    bool locked_ = false;
    bool lockReadOnly_ = false;
    DWORD lockOwnerThreadId_ = 0;

    bool hasPvLink_ = false;
    ProcessVerticesLink pvLink_{};
};

} // namespace bw::dx7
