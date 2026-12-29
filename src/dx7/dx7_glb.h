#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

namespace bw::dx7 {

inline constexpr uint32_t kGlbMaxMaterials = 4u;
inline constexpr size_t kGlbMaxFileBytes = 32u * 1024u * 1024u;

enum class GlbUpAxis : uint8_t {
    GltfY = 0u, // Convert right-handed glTF Y-up (x, y, z) to SoA Z-up (x, -z, y).
    SoaZ = 1u,  // Pass through coordinates as-is in SoA Z-up space.
};

struct InstancedMeshVertex {
    float pos[3];
    float normal[3];
    float uv[2];
    float color[4];
};
static_assert(sizeof(InstancedMeshVertex) == 48, "InstancedMeshVertex must be 48 bytes");
static_assert(std::is_trivially_copyable_v<InstancedMeshVertex>, "InstancedMeshVertex must be trivially copyable");
static_assert(std::is_standard_layout_v<InstancedMeshVertex>, "InstancedMeshVertex must have standard layout");

struct GlbSubmesh {
    uint32_t materialIndex = 0u;
    uint32_t indexOffset = 0u;
    uint32_t indexCount = 0u;
    // Indices in [indexOffset, indexOffset + indexCount) are 0-based relative to baseVertex.
    // Pass static_cast<INT>(submesh.baseVertex) as BaseVertexLocation to DrawIndexedInstanced.
    uint32_t baseVertex = 0u;
    uint32_t vertexCount = 0u;
};

struct GlbEmbeddedImage {
    std::vector<uint8_t> bytes;
    std::string mimeType;
};

struct GlbMeshData {
    std::vector<InstancedMeshVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<GlbSubmesh> submeshes;
    std::vector<GlbEmbeddedImage> embeddedImages;
    std::array<int32_t, kGlbMaxMaterials> materialBaseColorImageIndex{-1, -1, -1, -1};
    float minPos[3] = {0.0f, 0.0f, 0.0f};
    float maxPos[3] = {0.0f, 0.0f, 0.0f};
    float height = 0.0f;
};

// Zero-dependency clean-room C++20 binary glTF 2.0 (.glb) static mesh loader.
// Fails closed on any header, chunk, JSON, bufferView, accessor, index, or cycle violation.
bool LoadGlbFromMemory(
    const uint8_t* data,
    size_t size,
    GlbUpAxis upAxis,
    GlbMeshData& outMesh,
    std::string* outError = nullptr
);

// Reads a .glb file from disk via Win32 CreateFileW/ReadFile (capped at kGlbMaxFileBytes)
// and parses it via LoadGlbFromMemory.
bool LoadGlbFromFile(
    const std::wstring& path,
    GlbUpAxis upAxis,
    GlbMeshData& outMesh,
    std::string* outError = nullptr
);

} // namespace bw::dx7
