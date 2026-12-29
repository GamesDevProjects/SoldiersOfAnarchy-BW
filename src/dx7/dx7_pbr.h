#pragma once

#include "dx7/dx7_assets.h"

#include <d3d11.h>
#include <windows.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bw::dx7 {

inline constexpr uint64_t kPbrManifestHotReloadIntervalMs = 500u;

struct PbrMaterialSpec {
    std::string id;
    std::string textureKey;   // lowercase filename (e.g. "hummer.png", "units_1.tga")
    std::string modelStem;    // empty = wildcard "*", else lowercase stem (e.g. "ural")
    uint32_t modelTagHash = 0u;
    std::string biome;        // empty = wildcard "*", else "temperate" / "winter" / "wueste"
    int alphaTest = -1;       // -1 = any, 0 = opaque only, 1 = alpha-tested only

    std::string albedoKey;    // logical key under bw_assets/ (required)
    std::string normalKey;    // logical key under bw_assets/ (optional)
    std::string ormKey;       // logical key under bw_assets/ (optional: R=AO, G=Rough, B=Metal, A=WindowMask)
    std::string emissiveKey;  // logical key under bw_assets/ (optional)

    float normalStrength = 1.0f;
    bool flipNormalY = false;
    float roughScale = 1.0f;
    float metalScale = 1.0f;
    float aoStrength = 1.0f;
    float emissiveIntensity = 1.0f;
    bool alphaCutout = false;

    // Stage 7 Building Recessed Window Parallax (driven by orm.a WindowMask; disabled by default).
    bool windowParallax = false;
    float windowDepth = 2.2f;
    float windowRoomSize = 3.2f;
    float windowGlassRough = 0.10f;
    float windowNightGlow = 0.35f;
};

struct ResolvedPbrMaterial {
    ID3D11ShaderResourceView* albedoSrv = nullptr;
    ID3D11ShaderResourceView* normalSrv = nullptr;
    ID3D11ShaderResourceView* ormSrv = nullptr;
    ID3D11ShaderResourceView* emissiveSrv = nullptr;
    bool normalIsBc5 = false;
    float normalStrength = 1.0f;
    bool flipNormalY = false;
    float roughScale = 1.0f;
    float metalScale = 1.0f;
    float aoStrength = 1.0f;
    float emissiveIntensity = 1.0f;
    bool windowParallax = false;
    float windowDepth = 2.2f;
    float windowRoomSize = 3.2f;
    float windowGlassRough = 0.10f;
    float windowNightGlow = 0.35f;
};

// Pure parser for bw_assets/pbr/materials.ini (exposed for unit tests).
std::vector<PbrMaterialSpec> ParsePbrManifestText(const std::string& text);

// Pure priority matcher selecting the most specific material entry for a draw call.
// Returns nullptr when no entry matches.
const PbrMaterialSpec* MatchPbrMaterialSpec(
    const std::vector<PbrMaterialSpec>& candidates,
    std::string_view biome,
    uint32_t modelTagHash,
    bool alphaTestActive
) noexcept;

// Thread-safe PBR material manifest & lookup registry backed by Dx7AssetManager.
// Automatically performs throttled (~500 ms) live hot-reload of bw_assets/pbr/materials.ini.
class Dx7PbrRegistry final {
public:
    Dx7PbrRegistry() = default;
    ~Dx7PbrRegistry() = default;

    Dx7PbrRegistry(const Dx7PbrRegistry&) = delete;
    Dx7PbrRegistry& operator=(const Dx7PbrRegistry&) = delete;

    // Resolves a PBR material and loads/fetches its D3D11 SRVs through assetManager.
    // Returns false immediately when textureKey has no manifest entry or albedo fails to load.
    bool ResolveForDraw(
        ID3D11Device* device,
        Dx7AssetManager& assetManager,
        const std::wstring& baseDir,
        std::string_view textureKey,
        std::string_view biome,
        uint32_t modelTagHash,
        bool alphaTestActive,
        ResolvedPbrMaterial& outMaterial
    );

    // Resets cached manifest state (called on backend shutdown / baseDir change).
    void Reset() noexcept;

    size_t GetMaterialCount() const noexcept;

private:
    void EnsureManifestLoadedLocked(const std::wstring& baseDir, uint64_t nowTickMs);
    void IndexSpecsLocked(std::vector<PbrMaterialSpec>&& specs);

    mutable std::mutex mutex_;
    std::wstring cachedBaseDir_;
    std::wstring manifestPath_;
    bool manifestLoadedOnce_ = false;
    bool hasLastWriteTime_ = false;
    FILETIME lastWriteTime_{};
    uint64_t lastFileSize_ = 0u;
    uint64_t lastCheckTickMs_ = 0u;
    size_t materialCount_ = 0u;
    std::unordered_map<std::string, std::vector<PbrMaterialSpec>> byTexture_;
};

} // namespace bw::dx7
