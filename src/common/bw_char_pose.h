#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace bw {

inline constexpr uint32_t kBwSkinnedMeshMagic = 0x4D535742u; // 'BWSM'
inline constexpr uint32_t kBwSkinnedMeshVersion = 1u;

inline constexpr uint32_t kBwAnimBankMagic = 0x41535742u; // 'BWSA'
inline constexpr uint32_t kBwAnimBankVersion = 1u;

inline constexpr uint32_t kBwCharMaxBones = 64u;
inline constexpr uint32_t kBwCharMaxSockets = 32u;
inline constexpr uint32_t kBwCharRigCount = 5u;
inline constexpr float kBwCharDefaultAnimFps = 10.0f;
inline constexpr float kBwCharMinCrossfadeSec = 0.08f;
inline constexpr float kBwCharMaxCrossfadeSec = 0.12f;
inline constexpr float kBwCharDefaultCrossfadeSec = 0.10f;
inline constexpr double kBwCharDefaultStaleTimeoutSec = 5.0;
inline constexpr size_t kBwCharMaxFileBytes = 64u * 1024u * 1024u;

enum class BwCharRigId : uint32_t {
    ConMann = 0u,
    ConFrau = 1u,
    NitroMan = 2u,
    Monk = 3u,
    UnbornKnight = 4u,
    Count = 5u,
};

enum class BwCharMaterialSlot : uint32_t {
    Body = 0u,
    Head = 1u,
    Beret = 2u,
    Nvg = 3u,
    LongHair = 4u,
    Beard = 5u,
    Coat = 6u,
    Cowl = 7u,
    Glasses = 8u,
    WeaponBuiltin = 9u,
    Count = 10u,
};

inline constexpr uint32_t kBwCharMaxMaterialSlots =
    static_cast<uint32_t>(BwCharMaterialSlot::Count);

enum class BwCharSocketId : uint32_t {
    WeaponRight = 0u, // dmyw_001
    WeaponLeft = 1u,  // dmyw_002
    Middle = 2u,      // dmyp_middle
    Count = 3u,
};

// Canonical character asset/material/animation key hash:
// extracts basename after last '/' or '\', strips final file extension (e.g. .png/.dds/.diff3D),
// lowercases ASCII, and returns 32-bit FNV-1a hash (0 for empty stem; non-empty hashes never return 0).
constexpr uint32_t CharKeyHash(std::string_view key) noexcept {
    size_t start = 0u;
    for (size_t i = 0u; i < key.size(); ++i) {
        if (key[i] == '/' || key[i] == '\\') {
            start = i + 1u;
        }
    }
    const std::string_view base = key.substr(start);
    if (base.empty()) {
        return 0u;
    }

    size_t end = base.size();
    for (size_t i = base.size(); i > 0u; --i) {
        if (base[i - 1u] == '.') {
            end = i - 1u;
            break;
        }
    }
    const std::string_view stem = base.substr(0u, end);
    if (stem.empty()) {
        return 0u;
    }

    uint32_t h = 2166136261u;
    for (char ch : stem) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<unsigned char>(c - 'A' + 'a');
        }
        h ^= static_cast<uint32_t>(c);
        h *= 16777619u;
    }
    return (h == 0u) ? 1u : h;
}

// Returns the normalized stem string hashed by CharKeyHash (empty if stem is empty).
std::string NormalizeCharKey(std::string_view key);

// 4x4 row-major DirectX row-vector matrix (v_out = v_in * M, translation in m[12..14]).
struct BwMat4 {
    float m[16];
};
static_assert(sizeof(BwMat4) == 64, "BwMat4 must be 64 bytes");
static_assert(std::is_trivially_copyable_v<BwMat4>, "BwMat4 must be trivially copyable");
static_assert(std::is_standard_layout_v<BwMat4>, "BwMat4 must have standard layout");

// Binary .bwmesh v1 file structures (little-endian, zero padding).
struct BwSkinnedMeshHeader {
    uint32_t magic;        // kBwSkinnedMeshMagic ('BWSM')
    uint32_t version;      // kBwSkinnedMeshVersion (1)
    uint32_t vertexCount;  // >= 1
    uint32_t indexCount;   // >= 3, multiple of 3
    uint32_t submeshCount; // >= 1
    uint32_t boneCount;    // 1..64
    uint32_t socketCount;  // 0..kBwCharMaxSockets
    uint32_t flags;        // reserved (0)
};
static_assert(sizeof(BwSkinnedMeshHeader) == 32, "BwSkinnedMeshHeader must be 32 bytes");
static_assert(std::is_trivially_copyable_v<BwSkinnedMeshHeader>, "BwSkinnedMeshHeader must be POD");
static_assert(std::is_standard_layout_v<BwSkinnedMeshHeader>, "BwSkinnedMeshHeader must have standard layout");

struct BwSkinnedVertex {
    float pos[3];
    float normal[3];
    float tangent[4]; // xyz tangent + w bitangent handedness
    float uv[2];
    uint8_t joints[4];
    uint8_t weights[4];
};
static_assert(sizeof(BwSkinnedVertex) == 56, "BwSkinnedVertex must be 56 bytes");
static_assert(std::is_trivially_copyable_v<BwSkinnedVertex>, "BwSkinnedVertex must be POD");
static_assert(std::is_standard_layout_v<BwSkinnedVertex>, "BwSkinnedVertex must have standard layout");

struct BwSkinnedSubmesh {
    uint32_t indexOffset;  // multiple of 3
    uint32_t indexCount;   // >= 3, multiple of 3
    uint32_t materialSlot; // 0..9 (BwCharMaterialSlot)
};
static_assert(sizeof(BwSkinnedSubmesh) == 12, "BwSkinnedSubmesh must be 12 bytes");
static_assert(std::is_trivially_copyable_v<BwSkinnedSubmesh>, "BwSkinnedSubmesh must be POD");
static_assert(std::is_standard_layout_v<BwSkinnedSubmesh>, "BwSkinnedSubmesh must have standard layout");

struct BwSkeletonBone {
    int32_t parentIndex;     // -1 for root; strictly < boneIdx for topological order
    float invBindMatrix[16]; // row-major 4x4 DirectX row-vector inverse bind matrix
    float bindPos[3];
    float bindRot[4];        // quaternion (x, y, z, w)
    float bindScale[3];
    uint32_t nameHash;
};
static_assert(sizeof(BwSkeletonBone) == 112, "BwSkeletonBone must be 112 bytes");
static_assert(std::is_trivially_copyable_v<BwSkeletonBone>, "BwSkeletonBone must be POD");
static_assert(std::is_standard_layout_v<BwSkeletonBone>, "BwSkeletonBone must have standard layout");

struct BwMeshSocket {
    uint32_t socketId;           // 0=dmyw_001, 1=dmyw_002, 2=dmyp_middle
    int32_t boneIndex;           // 0..boneCount-1
    float localOffsetMatrix[16]; // row-major 4x4 DirectX row-vector matrix
};
static_assert(sizeof(BwMeshSocket) == 72, "BwMeshSocket must be 72 bytes");
static_assert(std::is_trivially_copyable_v<BwMeshSocket>, "BwMeshSocket must be POD");
static_assert(std::is_standard_layout_v<BwMeshSocket>, "BwMeshSocket must have standard layout");

struct BwSkinnedMesh {
    std::vector<BwSkinnedVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<BwSkinnedSubmesh> submeshes;
    std::vector<BwSkeletonBone> bones;
    std::vector<BwMeshSocket> sockets;

    const BwMeshSocket* FindSocket(uint32_t socketId) const noexcept;
};

// Binary .bwanim v1 file structures (little-endian, zero padding).
struct BwAnimBankHeader {
    uint32_t magic;     // kBwAnimBankMagic ('BWSA')
    uint32_t version;   // kBwAnimBankVersion (1)
    uint32_t boneCount; // 1..64
    uint32_t clipCount; // >= 1
};
static_assert(sizeof(BwAnimBankHeader) == 16, "BwAnimBankHeader must be 16 bytes");
static_assert(std::is_trivially_copyable_v<BwAnimBankHeader>, "BwAnimBankHeader must be POD");
static_assert(std::is_standard_layout_v<BwAnimBankHeader>, "BwAnimBankHeader must have standard layout");

struct BwAnimClipDesc {
    uint32_t stemHash;       // CharKeyHash of animation clip stem
    uint32_t frameCount;     // >= 1
    float fps;               // > 0 (0 normalized to 10.0f on load)
    uint32_t firstKeyOffset; // start index in BwAnimBank::keys (frameCount * boneCount transforms)
};
static_assert(sizeof(BwAnimClipDesc) == 16, "BwAnimClipDesc must be 16 bytes");
static_assert(std::is_trivially_copyable_v<BwAnimClipDesc>, "BwAnimClipDesc must be POD");
static_assert(std::is_standard_layout_v<BwAnimClipDesc>, "BwAnimClipDesc must have standard layout");

struct BwBoneTransform {
    float pos[3];
    float rot[4];   // quaternion (x, y, z, w)
    float scale[3];
};
static_assert(sizeof(BwBoneTransform) == 40, "BwBoneTransform must be 40 bytes");
static_assert(std::is_trivially_copyable_v<BwBoneTransform>, "BwBoneTransform must be POD");
static_assert(std::is_standard_layout_v<BwBoneTransform>, "BwBoneTransform must have standard layout");

struct BwAnimBank {
    uint32_t boneCount = 0u;
    std::vector<BwAnimClipDesc> clips;
    std::vector<BwBoneTransform> keys;
    std::unordered_map<uint32_t, uint32_t> clipIndexByStem;

    const BwAnimClipDesc* FindClip(uint32_t stemHash) const noexcept;
    const BwAnimClipDesc* FindClipByName(std::string_view stem) const noexcept;
};

// Zero-dependency strict binary loaders. Fail closed and clear 'out' on any error.
bool LoadBwSkinnedMesh(
    const void* data,
    size_t size,
    BwSkinnedMesh& out,
    std::string* outError = nullptr
);

bool LoadBwSkinnedMeshFromFile(
    const std::wstring& path,
    BwSkinnedMesh& out,
    std::string* outError = nullptr
);

bool LoadBwAnimBank(
    const void* data,
    size_t size,
    BwAnimBank& out,
    std::string* outError = nullptr
);

bool LoadBwAnimBankFromFile(
    const std::wstring& path,
    BwAnimBank& out,
    std::string* outError = nullptr
);

// Row-vector DirectX math helpers.
BwMat4 BwMat4Identity() noexcept;
BwMat4 BwMat4Multiply(const BwMat4& a, const BwMat4& b) noexcept;
BwMat4 BwMat4FromTrs(const float pos[3], const float rot[4], const float scale[3]) noexcept;
void BwQuatNormalize(const float in[4], float out[4]) noexcept;
void BwQuatSlerp(const float a[4], const float b[4], float t, float out[4]) noexcept;
void BwTransformPointRowVector(const float p[3], const BwMat4& m, float out[3]) noexcept;

// Resolves elapsed time over [startFrame, endFrame] (supports reverse endFrame < startFrame,
// single-frame startFrame == endFrame, clamping, and looping) into a continuous clip floatFrame.
float ResolveClipRangeFrame(
    float startFrame,
    float endFrame,
    float elapsedSec,
    float fps,
    bool loop
) noexcept;

// Pose evaluation request & output structs.
struct BwCharPoseRequest {
    uint64_t entityKey = 0u;    // 0 = stateless evaluation (no crossfade cache)
    uint32_t animStemHash = 0u; // CharKeyHash of animation clip stem
    float floatFrame = 0.0f;    // continuous clip frame (used when useFrameRange == false)
    bool loop = true;           // wrap [0, frameCount) when true, clamp [0, frameCount-1] when false

    // Optional range-based playback (supports reverse playback when endFrame < startFrame).
    bool useFrameRange = false;
    float startFrame = 0.0f;
    float endFrame = 0.0f;
    float clipTimeSec = 0.0f;
    float overrideFps = 0.0f;   // 0 = use clip's fps (default 10.0f)

    // Monotonic timestamp in seconds for per-entity crossfade and stale-entry sweep.
    double evalTimeSec = 0.0;
};

struct BwCharPoseResult {
    uint32_t boneCount = 0u;
    std::array<BwMat4, kBwCharMaxBones> skinMatrices{};
    std::array<BwMat4, kBwCharMaxBones> modelBoneMatrices{};
    bool hasWeaponRightSocket = false;
    bool hasWeaponLeftSocket = false;
    bool hasMiddleSocket = false;
    BwMat4 weaponRightSocket{}; // dmyw_001
    BwMat4 weaponLeftSocket{};  // dmyw_002
    BwMat4 middleSocket{};      // dmyp_middle
    bool crossfading = false;
    float crossfadeAlpha = 1.0f;
};

// Thread-safe CPU pose & socket evaluator with per-entity 80-120 ms clip crossfade cache.
class BwCharPoseEvaluator final {
public:
    BwCharPoseEvaluator() = default;
    ~BwCharPoseEvaluator() = default;

    BwCharPoseEvaluator(const BwCharPoseEvaluator&) = delete;
    BwCharPoseEvaluator& operator=(const BwCharPoseEvaluator&) = delete;

    // Clamped to [0.08f, 0.12f] seconds (default 0.10f).
    void SetCrossfadeDurationSec(float seconds) noexcept;
    float GetCrossfadeDurationSec() const noexcept;

    void SetStaleEntryTimeoutSec(double seconds) noexcept;
    double GetStaleEntryTimeoutSec() const noexcept;

    // Evaluates bone skinning palette (up to 64 4x4 matrices) and named socket matrices.
    bool EvaluatePose(
        const BwSkinnedMesh& mesh,
        const BwAnimBank* animBank,
        const BwCharPoseRequest& request,
        BwCharPoseResult& outResult
    );

    // Evaluates a single character-local 4x4 socket matrix (e.g. dmyw_001 / dmyw_002 / dmyp_middle).
    bool EvaluateSocket(
        const BwSkinnedMesh& mesh,
        const BwAnimBank* animBank,
        const BwCharPoseRequest& request,
        uint32_t socketId,
        BwMat4& outSocketMatrix
    );

    // Removes cached entity entries inactive longer than staleEntryTimeoutSec.
    size_t SweepStaleEntries(double nowTimeSec);

    // Clears all cached entity crossfade state (call on level transitions / cache clear).
    void Reset() noexcept;

    size_t GetCachedEntityCount() const noexcept;

private:
    struct EntityPoseCache {
        uint32_t currentAnimStemHash = 0u;
        uint32_t boneCount = 0u;
        std::array<BwBoneTransform, kBwCharMaxBones> lastPose{};
        std::array<BwBoneTransform, kBwCharMaxBones> blendFromPose{};
        double blendStartTimeSec = 0.0;
        bool blending = false;
        double lastSeenTimeSec = 0.0;
    };

    void EvaluateLocalPoseLocked(
        const BwSkinnedMesh& mesh,
        const BwAnimBank* animBank,
        const BwCharPoseRequest& request,
        std::array<BwBoneTransform, kBwCharMaxBones>& outLocalPose,
        bool& outCrossfading,
        float& outCrossfadeAlpha
    );

    void MaybeAutoSweepLocked(double nowTimeSec);

    mutable std::mutex mutex_;
    float crossfadeDurationSec_ = kBwCharDefaultCrossfadeSec;
    double staleEntryTimeoutSec_ = kBwCharDefaultStaleTimeoutSec;
    double lastSweepTimeSec_ = 0.0;
    bool hasSweepTime_ = false;
    std::unordered_map<uint64_t, EntityPoseCache> entities_;
};

} // namespace bw
