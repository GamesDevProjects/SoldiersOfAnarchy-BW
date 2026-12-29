#pragma once

#include "dx7/dx7_abi.h"
#include "dx7/dx7_glb.h"
#include "dx7/dx7_shaders.h"

#include <windows.h>

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bw::dx7 {

inline constexpr uint64_t kMeshOverrideHotReloadIntervalMs = 500u;

enum class MeshOverrideAction : uint8_t {
    Replace = 0u,
    Hide = 1u,
};

enum class MeshBaseZMode : uint8_t {
    AutoMinZ = 0u,
    Origin = 1u,
    Fixed = 2u,
};

struct MeshOverrideSubmeshMaterial {
    std::string albedoKey;       // optional logical key under bw_assets/
    std::string normalKey;       // optional logical key under bw_assets/
    std::string ormKey;          // optional logical key under bw_assets/
    bool foliage = false;
    bool alphaCutout = false;
    float normalStrength = 1.0f; // clamped [0.0, 3.0]
    float roughScale = 1.0f;     // clamped [0.05, 3.0]
    float metalScale = 1.0f;     // clamped [0.0, 3.0]
    float aoStrength = 1.0f;     // clamped [0.0, 2.0]
    float sssStrength = 0.35f;   // clamped [0.0, 2.0]
};

struct MeshOverrideSpec {
    std::string id;
    std::string modelStem;       // required, lowercase (e.g. "birke1", "birke1_h_s2")
    uint32_t modelTagHash = 0u;  // dx7_bridge::HashModelTagAscii(modelStem)
    std::string textureKey;      // empty = wildcard "*", else lowercase basename (e.g. "birken.tga")
    std::string biome;           // empty = wildcard "*", else "temperate" / "winter" / "wueste"

    MeshOverrideAction action = MeshOverrideAction::Replace;
    std::string meshKey;         // required for Replace; validated logical path under bw_assets/
    GlbUpAxis upAxis = GlbUpAxis::GltfY;

    MeshBaseZMode baseZMode = MeshBaseZMode::AutoMinZ;
    float baseZCm = 0.0f;
    float scale = 1.0f;          // clamped [0.05, 10.0]
    float scaleX = 1.0f;         // clamped [0.05, 10.0]; defaults to scale when ScaleX omitted
    float scaleY = 1.0f;         // clamped [0.05, 10.0]; defaults to scale when ScaleY omitted
    float scaleZ = 1.0f;         // clamped [0.05, 10.0]; defaults to scale when ScaleZ omitted

    bool fallFromVertices = false;
    float swayAmplitude = 0.05f; // clamped [0.0, 0.50]
    float leafFlutter = 0.015f;  // clamped [0.0, 0.15]
    bool bushBend = false;
    float snowAmount = 0.0f;     // clamped [0.0, 1.0]

    std::array<MeshOverrideSubmeshMaterial, kGlbMaxMaterials> materials{};
};

// Pure logical asset path validator (rejects traversal '..', '.', leading/trailing slashes,
// drive letters, NTFS alternate data streams, and invalid path characters) without requiring
// the referenced file to exist on disk.
bool ValidateOverrideLogicalPath(std::string_view logicalPath, std::string& outNormalized);

// Pure parser for bw_assets/models/overrides.ini (exposed for unit tests).
std::vector<MeshOverrideSpec> ParseMeshOverrideManifestText(const std::string& text);

// Pure deterministic priority matcher selecting the most specific override for a draw call.
// Scoring: exact Texture (+8) + exact Biome (+4).
// When modelTagHash != 0, also enforces exact Model hash match against candidates.
const MeshOverrideSpec* MatchMeshOverrideSpec(
    const std::vector<MeshOverrideSpec>& candidates,
    std::string_view textureKey,
    std::string_view biome,
    uint32_t modelTagHash = 0u
) noexcept;

// Computes minimum finite local Z coordinate from recorded vanilla vertices (for BaseZMode::AutoMinZ).
float ComputeMinVertexZ(
    const NormalizedFfpVertex* verts,
    uint32_t vertCount,
    float fallbackZ = 0.0f
) noexcept;

// Builds row-vector D3D matrix
// M = (optionalFallRot ? *optionalFallRot : I) * S(100*scaleX, 100*scaleY, 100*scaleZ) * T(0, 0, baseZCm)
// mapping .glb meter coordinates (trunk base at (0,0,0)) into retail .diff3D centimeter space.
D3DMATRIX ComputeOverrideLocalToDiff3dMatrix(
    float baseZCm,
    float scaleX,
    float scaleY,
    float scaleZ,
    const D3DMATRIX* optionalFallRot = nullptr
) noexcept;

D3DMATRIX ComputeOverrideLocalToDiff3dMatrix(
    float baseZCm,
    float scale,
    const D3DMATRIX* optionalFallRot = nullptr
) noexcept;

// Derives shortest-arc row-vector rotation matrix from +Z (0, 0, 1) to the upper-half centroid
// direction of recorded _h_s2 local vertices relative to (0, 0, baseZCm).
// Outputs identity when upright within 2 degrees or degenerate; handles 180-degree flips safely.
bool ComputeFallRotationFromVertices(
    const NormalizedFfpVertex* verts,
    uint32_t vertCount,
    float baseZCm,
    D3DMATRIX& outRot
) noexcept;

// Thread-safe manifest registry for bw_assets/models/overrides.ini with throttled (~500 ms)
// GetFileAttributesExW (FILETIME + fileSize) hot-reload matching Dx7PbrRegistry.
class Dx7MeshOverrideRegistry final {
public:
    Dx7MeshOverrideRegistry() = default;
    ~Dx7MeshOverrideRegistry() = default;

    Dx7MeshOverrideRegistry(const Dx7MeshOverrideRegistry&) = delete;
    Dx7MeshOverrideRegistry& operator=(const Dx7MeshOverrideRegistry&) = delete;

    bool HasAnyOverrides(const std::wstring& baseDir);
    bool HasAnyOverridesAt(const std::wstring& baseDir, uint64_t nowTickMs);

    bool Lookup(
        const std::wstring& baseDir,
        uint32_t modelTagHash,
        std::string_view textureKey,
        std::string_view biome,
        MeshOverrideSpec& outSpec
    );

    bool LookupAt(
        const std::wstring& baseDir,
        uint32_t modelTagHash,
        std::string_view textureKey,
        std::string_view biome,
        uint64_t nowTickMs,
        MeshOverrideSpec& outSpec
    );

    void Reset() noexcept;
    size_t GetOverrideCount() const noexcept;

private:
    void EnsureManifestLoadedLocked(const std::wstring& baseDir, uint64_t nowTickMs);
    void IndexSpecsLocked(std::vector<MeshOverrideSpec>&& specs);

    mutable std::mutex mutex_;
    std::wstring cachedBaseDir_;
    std::wstring manifestPath_;
    bool manifestLoadedOnce_ = false;
    bool hasLastWriteTime_ = false;
    FILETIME lastWriteTime_{};
    uint64_t lastFileSize_ = 0u;
    uint64_t lastCheckTickMs_ = 0u;
    size_t overrideCount_ = 0u;
    std::unordered_map<uint32_t, std::vector<MeshOverrideSpec>> byModelHash_;
};

} // namespace bw::dx7
