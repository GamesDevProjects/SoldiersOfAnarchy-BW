#pragma once

#include <d3d11.h>
#include <windows.h>

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace bw::dx7 {

inline constexpr uint32_t kMaxAssetTextureDimension = 8192u;
inline constexpr uint64_t kAssetHotReloadIntervalMs = 500u;

struct TextureLoadOptions {
    bool srgb = false;
    bool generateMips = true;
    bool preserveAlphaCoverage = false;
    float alphaCoverageRef = 0.38f;
    bool weightMipsByAlpha = true;
};

struct DecodedTexture2D {
    struct MipSlice {
        uint32_t width = 0u;
        uint32_t height = 0u;
        uint32_t rowPitch = 0u;
        uint32_t slicePitch = 0u;
        std::vector<uint8_t> data;
    };

    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t mipCount = 0u;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::vector<MipSlice> mips;
};

// Safely resolves a logical asset key (e.g. "terrain/grass_atlas" or "terrain/grass_atlas.png")
// under <baseDir>\bw_assets\. Rejects empty keys, leading slashes, drive letters, NTFS streams,
// and any ".." or "." path traversal segment. For extensionless keys, probes in priority order:
// .dds -> .png -> .tga -> .jpg -> .bmp. Returns empty wstring if invalid or not found.
std::wstring ResolveAssetPath(const std::wstring& baseDir, std::string_view logicalKey);

// Pure CPU DDS decoder supporting legacy D3D9 headers (DXT1/BC1, DXT3/BC2, DXT5/BC3,
// ATI2/BC5U, uncompressed 32-bit RGBA8/BGRA8) and DX10 headers (RGBA8, BGRA8, BC1, BC2,
// BC3, BC5, BC7) with strict bounds validation. Keeps BC5_UNORM strictly linear.
// When an uncompressed 1-mip RGBA8/BGRA8 DDS is decoded with opts.generateMips == true,
// generates a full premultiplied-safe mipmap chain (with optional alpha-coverage preservation).
bool DecodeDdsFromMemory(
    const uint8_t* bytes,
    size_t size,
    const TextureLoadOptions& opts,
    DecodedTexture2D& outTex
);

// Pure CPU image decoder. Auto-detects "DDS " magic and delegates to DecodeDdsFromMemory;
// otherwise decodes PNG/TGA/JPG/BMP to 4-channel RGBA8 via vendored stb_image.h and builds
// optional premultiplied-safe CPU mipmaps with optional foliage alpha-coverage preservation.
bool DecodeImageFromMemory(
    const uint8_t* bytes,
    size_t size,
    const TextureLoadOptions& opts,
    DecodedTexture2D& outTex
);

// Reusable D3D11 external texture/asset manager for bw_assets/ (Stage 5.5 grass atlas and
// Stage 6+ PBR material textures). Internal backend resource (does not touch
// D3D11Backend::g_liveGpuResourceCount; released deterministically on Shutdown / ReleaseAll).
class Dx7AssetManager final {
public:
    Dx7AssetManager() = default;
    ~Dx7AssetManager() { ReleaseAll(); }

    Dx7AssetManager(const Dx7AssetManager&) = delete;
    Dx7AssetManager& operator=(const Dx7AssetManager&) = delete;

    // Returns a cached (or newly loaded) non-owning ID3D11ShaderResourceView* for logicalKey
    // under <baseDir>\bw_assets\. Automatically performs throttled (~500 ms) live hot-reload
    // checks when files change on disk or when a previously missing file appears.
    ID3D11ShaderResourceView* GetOrLoadTexture(
        ID3D11Device* device,
        const std::wstring& baseDir,
        std::string_view logicalKey,
        const TextureLoadOptions& opts = {}
    );

    // Deterministic-clock overload for unit tests (uses caller-provided tick counter in ms).
    ID3D11ShaderResourceView* GetOrLoadTextureAt(
        ID3D11Device* device,
        const std::wstring& baseDir,
        std::string_view logicalKey,
        const TextureLoadOptions& opts,
        uint64_t nowTickMs
    );

    // Throttled (~500 ms) hot-reload check for all cached variants matching logicalKey.
    // Returns true if at least one cached texture was reloaded from disk.
    bool MaybeHotReloadTexture(ID3D11Device* device, std::string_view logicalKey);
    bool MaybeHotReloadTextureAt(ID3D11Device* device, std::string_view logicalKey, uint64_t nowTickMs);

    // Releases all cached D3D11 textures and SRVs deterministically.
    void ReleaseAll() noexcept;

    size_t GetCachedEntryCount() const noexcept;
    uint64_t GetLoadAttemptCountForTest() const noexcept;

    bool TryGetTextureInfo(
        const std::wstring& baseDir,
        std::string_view logicalKey,
        const TextureLoadOptions& opts,
        uint32_t& outWidth,
        uint32_t& outHeight,
        uint32_t& outMipCount,
        DXGI_FORMAT& outFormat
    ) const noexcept;

private:
    struct CacheKey {
        std::wstring baseDir;
        std::string logicalKey;
        bool srgb = false;
        bool generateMips = true;
        bool preserveAlphaCoverage = false;
        bool weightMipsByAlpha = true;
        uint32_t alphaCoverageRefBits = 0u;

        bool operator<(const CacheKey& rhs) const noexcept;
    };

    struct CachedTextureEntry {
        ID3D11Texture2D* texture = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        std::wstring resolvedPath;
        FILETIME lastWriteTime{};
        uint64_t fileSize = 0u;
        uint64_t lastProbeTickMs = 0u;
        uint32_t width = 0u;
        uint32_t height = 0u;
        uint32_t mipCount = 0u;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        bool missing = true;
        bool loadFailed = false;
    };

    static CacheKey MakeCacheKey(
        const std::wstring& baseDir,
        const std::string& normalizedKey,
        const TextureLoadOptions& opts
    );

    bool LoadOrReloadEntryLocked(
        ID3D11Device* device,
        const CacheKey& key,
        const TextureLoadOptions& opts,
        CachedTextureEntry& entry,
        uint64_t nowTickMs,
        bool isInitialLoad
    );

    void ReleaseAllLocked() noexcept;

    mutable std::mutex mutex_;
    ID3D11Device* ownerDevice_ = nullptr;
    std::map<CacheKey, CachedTextureEntry> cache_;
    uint64_t loadAttemptCount_ = 0u;
};

} // namespace bw::dx7
