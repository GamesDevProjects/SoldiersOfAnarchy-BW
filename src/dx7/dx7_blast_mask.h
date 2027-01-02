#pragma once

#include "dx7/dx7_bridge.h"

#include <d3d11.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <type_traits>
#include <vector>

namespace bw::dx7 {

inline constexpr uint32_t kBlastMaskSize = 1024u;
inline constexpr uint32_t kBlastMaskTexelCount = kBlastMaskSize * kBlastMaskSize;
inline constexpr uint32_t kBlastSidecarMagic = 0x43535742u; // "BWSC" little-endian
inline constexpr uint32_t kBlastSidecarVersion = 1u;
inline constexpr uint32_t kBlastSidecarEncodingPackBits = 1u;
inline constexpr uint32_t kBlastSidecarMaxPayloadBytes = 2u * 1024u * 1024u;

inline constexpr uint32_t kBlastFlagActive        = 1u << 0;
inline constexpr uint32_t kBlastFlagGrassCutout   = 1u << 1;
inline constexpr uint32_t kBlastFlagTerrainScorch = 1u << 2;

struct alignas(16) BlastMaskConstants {
    float mapParams[4]; // x = invWorldWidth, y = invWorldHeight, z = terrainScorchStrength, w = bit_cast<float>(blastFlags)
    float tune[4];      // x = 0.68f grass cutout threshold, y = 0.15f grass singe start, z = 0.85f max terrain char blend, w = 0
};
static_assert(sizeof(BlastMaskConstants) == 32, "BlastMaskConstants must be 32 bytes");
static_assert(sizeof(BlastMaskConstants) % 16 == 0, "BlastMaskConstants must be 16-byte aligned");
static_assert(std::is_trivially_copyable_v<BlastMaskConstants>, "BlastMaskConstants must be POD");
static_assert(std::is_standard_layout_v<BlastMaskConstants>, "BlastMaskConstants must have standard layout");

struct BlastSidecarHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t width;
    uint32_t height;
    float worldWidth;
    float worldHeight;
    uint32_t encoding;
    uint32_t payloadBytes;
    uint32_t payloadCrc32;
};
static_assert(sizeof(BlastSidecarHeader) == 36, "BlastSidecarHeader must be 36 bytes");
static_assert(std::is_trivially_copyable_v<BlastSidecarHeader>, "BlastSidecarHeader must be POD");
static_assert(std::is_standard_layout_v<BlastSidecarHeader>, "BlastSidecarHeader must have standard layout");

inline BlastMaskConstants MakeBlastMaskConstants(
    float worldWidth,
    float worldHeight,
    float terrainScorchStrength,
    uint32_t blastFlags
) noexcept {
    BlastMaskConstants cb{};
    const bool validBounds =
        std::isfinite(worldWidth) && std::isfinite(worldHeight) &&
        worldWidth >= kMinBlastMapBound && worldWidth <= kMaxBlastMapBound &&
        worldHeight >= kMinBlastMapBound && worldHeight <= kMaxBlastMapBound;
    cb.mapParams[0] = validBounds ? (1.0f / worldWidth) : 0.0f;
    cb.mapParams[1] = validBounds ? (1.0f / worldHeight) : 0.0f;
    cb.mapParams[2] = std::isfinite(terrainScorchStrength)
        ? std::clamp(terrainScorchStrength, 0.0f, 1.0f)
        : 0.0f;
    cb.mapParams[3] = std::bit_cast<float>(blastFlags);
    cb.tune[0] = 0.68f;
    cb.tune[1] = 0.15f;
    cb.tune[2] = 0.85f;
    cb.tune[3] = 0.0f;
    return cb;
}

// Pure IEEE 802.3 CRC-32 (polynomial 0xEDB88320, standard init/final 0xFFFFFFFF).
uint32_t ComputeCrc32(const uint8_t* data, size_t size) noexcept;

// Pure PackBits-style RLE codec (zero external dependencies):
//   control byte 0..127   -> N+1 literal bytes follow (1..128)
//   control byte 128..255 -> repeat next byte (257 - B) times (2..129)
void EncodePackBitsRle(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outEncoded);
bool DecodePackBitsRle(const uint8_t* src, size_t srcSize, uint8_t* dst, size_t expectedDstSize) noexcept;

// CPU-authoritative snapshot used to preserve blast mask state across D3D11 device-lost
// backend recreation (including retry fallback if recreation fails).
struct BlastMaskCpuSnapshot {
    std::vector<uint8_t> grid;
    float worldWidth = 0.0f;
    float worldHeight = 0.0f;
    bool hasAnyBurn = false;
    bool valid = false;
};

// CPU-authoritative 1024x1024 world-space explosion & fire burn mask with dirty-rect
// R8_UNORM D3D11 synchronization and atomic PackBits-RLE + CRC-32 sidecar persistence.
// Internal backend resource (does not touch D3D11Backend::g_liveGpuResourceCount).
class Dx7BlastMask final {
public:
    Dx7BlastMask();
    ~Dx7BlastMask();

    Dx7BlastMask(const Dx7BlastMask&) = delete;
    Dx7BlastMask& operator=(const Dx7BlastMask&) = delete;

    // CPU grid operations (thread-safe via internal mutex_).
    void SetMapBounds(float worldWidth, float worldHeight) noexcept;
    bool GetMapBounds(float& outWorldWidth, float& outWorldHeight) const noexcept;
    bool StampCircle(const BwDx7BlastStamp& stamp) noexcept;
    void Clear() noexcept;
    bool HasAnyBurn() const noexcept;
    uint8_t SampleTexel(uint32_t x, uint32_t y) const noexcept;
    bool SampleWorld(float worldX, float worldY, uint8_t& outValue) const noexcept;

    // Snapshot transfer for device-lost backend recreation.
    // TakeCpuSnapshot and AdoptCpuSnapshot transfer the 1 MiB grid via O(1) swap (zero alloc, noexcept).
    bool TakeCpuSnapshot(BlastMaskCpuSnapshot& outSnapshot) noexcept;
    bool AdoptCpuSnapshot(BlastMaskCpuSnapshot& snapshot) noexcept;
    bool IsGpuFullDirty() const noexcept;

    // Applies drained bridge ops strictly in causal order: clear -> bounds -> stamps.
    void ApplyPendingOps(const PendingBlastOps& ops) noexcept;

    // Drains pending bridge ops from dx7_bridge and applies them atomically to the CPU grid.
    bool DrainBridgeOps() noexcept;

    // Atomic PackBits-RLE + IEEE CRC-32 sidecar persistence (.bwscorch).
    // SaveSidecar drains pending bridge ops first and deletes stale sidecar when empty.
    // LoadSidecar drains pending bridge ops first and validates strictly before swapping grid.
    bool SaveSidecar(const wchar_t* path);
    bool LoadSidecar(const wchar_t* path);

    // D3D11 GPU lifecycle (called on render thread under D3D11Backend::contextMutex_).
    // ReleaseGpuResources releases ONLY D3D11 COM objects, preserving CPU grid & bounds
    // across device-reset recovery.
    bool EnsureGpuResources(ID3D11Device* device);
    bool SyncToGpu(ID3D11Device* device, ID3D11DeviceContext* context);
    bool UpdateConstants(ID3D11DeviceContext* context, const BlastMaskConstants& cb);
    void ReleaseGpuResources() noexcept;

    bool HasGpuResources() const noexcept {
        return tex_ != nullptr && srv_ != nullptr && sampler_ != nullptr && cb_ != nullptr;
    }
    ID3D11Texture2D* GetTexture() const noexcept { return tex_; }
    ID3D11ShaderResourceView* GetSrv() const noexcept { return srv_; }
    ID3D11SamplerState* GetSampler() const noexcept { return sampler_; }
    ID3D11Buffer* GetConstantBuffer() const noexcept { return cb_; }

    uint64_t GetGpuFullUploadCount() const noexcept { return gpuFullUploads_; }
    uint64_t GetGpuDirtyUploadCount() const noexcept { return gpuDirtyUploads_; }

private:
    void SetMapBoundsLocked(float worldWidth, float worldHeight) noexcept;
    bool StampCircleLocked(const BwDx7BlastStamp& stamp) noexcept;
    void ClearLocked() noexcept;

    mutable std::mutex mutex_;
    std::vector<uint8_t> grid_;
    float worldWidth_ = 0.0f;
    float worldHeight_ = 0.0f;
    bool hasAnyBurn_ = false;
    bool dirtyValid_ = false;
    uint32_t dirtyMinX_ = 0u;
    uint32_t dirtyMinY_ = 0u;
    uint32_t dirtyMaxX_ = 0u;
    uint32_t dirtyMaxY_ = 0u;
    bool gpuFullDirty_ = false;

    ID3D11Device* gpuDevice_ = nullptr; // non-owning device tag for reset detection
    ID3D11Texture2D* tex_ = nullptr;
    ID3D11ShaderResourceView* srv_ = nullptr;
    ID3D11SamplerState* sampler_ = nullptr;
    ID3D11Buffer* cb_ = nullptr;
    uint64_t gpuFullUploads_ = 0u;
    uint64_t gpuDirtyUploads_ = 0u;
};

} // namespace bw::dx7
