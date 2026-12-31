#include "common/bw_char_pose.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bw {

namespace {

void SetError(std::string* outError, const char* msg) {
    if (outError) {
        *outError = msg ? msg : "";
    }
}

bool AllFinite(const float* values, size_t count) noexcept {
    for (size_t i = 0u; i < count; ++i) {
        if (!std::isfinite(values[i])) {
            return false;
        }
    }
    return true;
}

bool ReadFileToBytes(
    const std::wstring& path,
    size_t maxBytes,
    std::vector<uint8_t>& outBytes,
    std::string* outError
) {
    outBytes.clear();
    if (path.empty()) {
        SetError(outError, "empty file path");
        return false;
    }

    HANDLE file = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr
    );
    if (file == INVALID_HANDLE_VALUE) {
        SetError(outError, "failed to open file");
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart <= 0) {
        CloseHandle(file);
        SetError(outError, "file is empty or unreadable");
        return false;
    }
    if (static_cast<uint64_t>(fileSize.QuadPart) > static_cast<uint64_t>(maxBytes)) {
        CloseHandle(file);
        SetError(outError, "file exceeds maximum allowed size");
        return false;
    }

    const size_t totalSize = static_cast<size_t>(fileSize.QuadPart);
    outBytes.resize(totalSize);

    size_t offset = 0u;
    while (offset < totalSize) {
        const size_t remaining = totalSize - offset;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 16u * 1024u * 1024u));
        DWORD bytesRead = 0u;
        if (!ReadFile(file, outBytes.data() + offset, chunk, &bytesRead, nullptr) || bytesRead == 0u) {
            CloseHandle(file);
            outBytes.clear();
            SetError(outError, "short read while loading file");
            return false;
        }
        offset += static_cast<size_t>(bytesRead);
    }

    CloseHandle(file);
    return true;
}

void SampleClipFrames(
    uint32_t frameCount,
    float floatFrame,
    bool loop,
    uint32_t& outFrame0,
    uint32_t& outFrame1,
    float& outAlpha
) noexcept {
    if (frameCount <= 1u) {
        outFrame0 = 0u;
        outFrame1 = 0u;
        outAlpha = 0.0f;
        return;
    }

    if (!std::isfinite(floatFrame)) {
        floatFrame = 0.0f;
    }

    if (loop) {
        const float period = static_cast<float>(frameCount);
        float wrapped = std::fmod(floatFrame, period);
        if (wrapped < 0.0f) {
            wrapped += period;
        }
        if (wrapped >= period || !std::isfinite(wrapped)) {
            wrapped = 0.0f;
        }
        const uint32_t f0 = static_cast<uint32_t>(wrapped);
        outFrame0 = (f0 < frameCount) ? f0 : 0u;
        outFrame1 = (outFrame0 + 1u) % frameCount;
        outAlpha = std::clamp(wrapped - static_cast<float>(outFrame0), 0.0f, 1.0f);
        return;
    }

    const float maxFrame = static_cast<float>(frameCount - 1u);
    const float clamped = std::clamp(floatFrame, 0.0f, maxFrame);
    const uint32_t f0 = static_cast<uint32_t>(clamped);
    outFrame0 = std::min(f0, frameCount - 1u);
    outFrame1 = (outFrame0 + 1u < frameCount) ? (outFrame0 + 1u) : outFrame0;
    outAlpha = std::clamp(clamped - static_cast<float>(outFrame0), 0.0f, 1.0f);
}

BwBoneTransform BlendBoneTransform(
    const BwBoneTransform& a,
    const BwBoneTransform& b,
    float alpha
) noexcept {
    const float t = std::clamp(alpha, 0.0f, 1.0f);
    BwBoneTransform out{};
    for (int i = 0; i < 3; ++i) {
        out.pos[i] = a.pos[i] + (b.pos[i] - a.pos[i]) * t;
        out.scale[i] = a.scale[i] + (b.scale[i] - a.scale[i]) * t;
    }
    BwQuatSlerp(a.rot, b.rot, t, out.rot);
    return out;
}

void FillBindPose(
    const BwSkinnedMesh& mesh,
    std::array<BwBoneTransform, kBwCharMaxBones>& outPose
) noexcept {
    const size_t boneCount = std::min<size_t>(mesh.bones.size(), kBwCharMaxBones);
    for (size_t b = 0u; b < boneCount; ++b) {
        const BwSkeletonBone& bone = mesh.bones[b];
        BwBoneTransform tr{};
        std::memcpy(tr.pos, bone.bindPos, sizeof(tr.pos));
        BwQuatNormalize(bone.bindRot, tr.rot);
        std::memcpy(tr.scale, bone.bindScale, sizeof(tr.scale));
        outPose[b] = tr;
    }
}

void ComputeModelBoneMatrices(
    const BwSkinnedMesh& mesh,
    const std::array<BwBoneTransform, kBwCharMaxBones>& localPose,
    uint32_t maxBoneInclusive,
    std::array<BwMat4, kBwCharMaxBones>& outModelMatrices
) noexcept {
    const uint32_t boneCount = static_cast<uint32_t>(mesh.bones.size());
    const uint32_t limit = std::min(maxBoneInclusive + 1u, boneCount);
    for (uint32_t b = 0u; b < limit; ++b) {
        const BwBoneTransform& tr = localPose[b];
        const BwMat4 localMat = BwMat4FromTrs(tr.pos, tr.rot, tr.scale);
        const int32_t parent = mesh.bones[b].parentIndex;
        if (parent < 0) {
            outModelMatrices[b] = localMat;
        } else {
            outModelMatrices[b] = BwMat4Multiply(localMat, outModelMatrices[static_cast<size_t>(parent)]);
        }
    }
}

} // namespace

std::string NormalizeCharKey(std::string_view key) {
    size_t start = 0u;
    for (size_t i = 0u; i < key.size(); ++i) {
        if (key[i] == '/' || key[i] == '\\') {
            start = i + 1u;
        }
    }
    const std::string_view base = key.substr(start);
    if (base.empty()) {
        return {};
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
        return {};
    }

    std::string out;
    out.reserve(stem.size());
    for (char ch : stem) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<unsigned char>(c - 'A' + 'a');
        }
        out.push_back(static_cast<char>(c));
    }
    return out;
}

const BwMeshSocket* BwSkinnedMesh::FindSocket(uint32_t socketId) const noexcept {
    for (const BwMeshSocket& s : sockets) {
        if (s.socketId == socketId) {
            return &s;
        }
    }
    return nullptr;
}

const BwAnimClipDesc* BwAnimBank::FindClip(uint32_t stemHash) const noexcept {
    if (stemHash == 0u) {
        return nullptr;
    }
    const auto it = clipIndexByStem.find(stemHash);
    if (it == clipIndexByStem.end() || it->second >= clips.size()) {
        return nullptr;
    }
    return &clips[it->second];
}

const BwAnimClipDesc* BwAnimBank::FindClipByName(std::string_view stem) const noexcept {
    return FindClip(CharKeyHash(stem));
}

bool LoadBwSkinnedMesh(
    const void* data,
    size_t size,
    BwSkinnedMesh& out,
    std::string* outError
) {
    out = BwSkinnedMesh{};
    if (!data || size < sizeof(BwSkinnedMeshHeader)) {
        SetError(outError, "bwmesh buffer is null or smaller than header");
        return false;
    }
    if (size > kBwCharMaxFileBytes) {
        SetError(outError, "bwmesh buffer exceeds maximum allowed size");
        return false;
    }

    const auto* bytes = static_cast<const uint8_t*>(data);
    BwSkinnedMeshHeader hdr{};
    std::memcpy(&hdr, bytes, sizeof(hdr));

    if (hdr.magic != kBwSkinnedMeshMagic) {
        SetError(outError, "bwmesh invalid magic");
        return false;
    }
    if (hdr.version != kBwSkinnedMeshVersion) {
        SetError(outError, "bwmesh unsupported version");
        return false;
    }
    if (hdr.vertexCount == 0u) {
        SetError(outError, "bwmesh vertexCount must be >= 1");
        return false;
    }
    if (hdr.indexCount < 3u || (hdr.indexCount % 3u) != 0u) {
        SetError(outError, "bwmesh indexCount must be >= 3 and divisible by 3");
        return false;
    }
    if (hdr.submeshCount == 0u) {
        SetError(outError, "bwmesh submeshCount must be >= 1");
        return false;
    }
    if (hdr.boneCount == 0u || hdr.boneCount > kBwCharMaxBones) {
        SetError(outError, "bwmesh boneCount must be in [1, 64]");
        return false;
    }
    if (hdr.socketCount > kBwCharMaxSockets) {
        SetError(outError, "bwmesh socketCount exceeds maximum");
        return false;
    }

    const uint64_t vertsBytes = static_cast<uint64_t>(hdr.vertexCount) * sizeof(BwSkinnedVertex);
    const uint64_t idxBytes = static_cast<uint64_t>(hdr.indexCount) * sizeof(uint32_t);
    const uint64_t subBytes = static_cast<uint64_t>(hdr.submeshCount) * sizeof(BwSkinnedSubmesh);
    const uint64_t boneBytes = static_cast<uint64_t>(hdr.boneCount) * sizeof(BwSkeletonBone);
    const uint64_t sockBytes = static_cast<uint64_t>(hdr.socketCount) * sizeof(BwMeshSocket);
    const uint64_t totalBytes =
        static_cast<uint64_t>(sizeof(BwSkinnedMeshHeader)) +
        vertsBytes + idxBytes + subBytes + boneBytes + sockBytes;

    if (totalBytes > static_cast<uint64_t>(size)) {
        SetError(outError, "bwmesh payload truncated or count overflow");
        return false;
    }

    size_t offset = sizeof(BwSkinnedMeshHeader);
    BwSkinnedMesh parsed{};

    parsed.vertices.resize(hdr.vertexCount);
    std::memcpy(parsed.vertices.data(), bytes + offset, static_cast<size_t>(vertsBytes));
    offset += static_cast<size_t>(vertsBytes);

    parsed.indices.resize(hdr.indexCount);
    std::memcpy(parsed.indices.data(), bytes + offset, static_cast<size_t>(idxBytes));
    offset += static_cast<size_t>(idxBytes);

    parsed.submeshes.resize(hdr.submeshCount);
    std::memcpy(parsed.submeshes.data(), bytes + offset, static_cast<size_t>(subBytes));
    offset += static_cast<size_t>(subBytes);

    parsed.bones.resize(hdr.boneCount);
    std::memcpy(parsed.bones.data(), bytes + offset, static_cast<size_t>(boneBytes));
    offset += static_cast<size_t>(boneBytes);

    if (hdr.socketCount > 0u) {
        parsed.sockets.resize(hdr.socketCount);
        std::memcpy(parsed.sockets.data(), bytes + offset, static_cast<size_t>(sockBytes));
    }

    // Validate skeleton hierarchy (strict topological order, acyclic, finite transforms).
    for (uint32_t b = 0u; b < hdr.boneCount; ++b) {
        const BwSkeletonBone& bone = parsed.bones[b];
        if (bone.parentIndex < -1 || bone.parentIndex >= static_cast<int32_t>(b)) {
            SetError(outError, "bwmesh bone parentIndex violates topological order or bounds");
            return false;
        }
        if (!AllFinite(bone.invBindMatrix, 16u) ||
            !AllFinite(bone.bindPos, 3u) ||
            !AllFinite(bone.bindRot, 4u) ||
            !AllFinite(bone.bindScale, 3u)) {
            SetError(outError, "bwmesh bone contains non-finite float");
            return false;
        }
    }

    // Validate vertices (finite attributes, joint indices < boneCount, non-zero weight sum).
    for (const BwSkinnedVertex& v : parsed.vertices) {
        if (!AllFinite(v.pos, 3u) ||
            !AllFinite(v.normal, 3u) ||
            !AllFinite(v.tangent, 4u) ||
            !AllFinite(v.uv, 2u)) {
            SetError(outError, "bwmesh vertex contains non-finite float");
            return false;
        }
        uint32_t weightSum = 0u;
        for (int j = 0; j < 4; ++j) {
            if (static_cast<uint32_t>(v.joints[j]) >= hdr.boneCount) {
                SetError(outError, "bwmesh vertex joint index out of bone range");
                return false;
            }
            weightSum += static_cast<uint32_t>(v.weights[j]);
        }
        if (weightSum == 0u) {
            SetError(outError, "bwmesh vertex has all-zero skin weights");
            return false;
        }
    }

    // Validate triangle indices.
    for (uint32_t idx : parsed.indices) {
        if (idx >= hdr.vertexCount) {
            SetError(outError, "bwmesh triangle index out of vertex range");
            return false;
        }
    }

    // Validate submeshes.
    for (const BwSkinnedSubmesh& sub : parsed.submeshes) {
        if (sub.indexCount < 3u || (sub.indexCount % 3u) != 0u || (sub.indexOffset % 3u) != 0u) {
            SetError(outError, "bwmesh submesh index range is invalid or not triangle-aligned");
            return false;
        }
        const uint64_t subEnd =
            static_cast<uint64_t>(sub.indexOffset) + static_cast<uint64_t>(sub.indexCount);
        if (subEnd > static_cast<uint64_t>(hdr.indexCount)) {
            SetError(outError, "bwmesh submesh range exceeds indexCount");
            return false;
        }
        if (sub.materialSlot >= kBwCharMaxMaterialSlots) {
            SetError(outError, "bwmesh submesh materialSlot out of range");
            return false;
        }
    }

    // Validate sockets.
    for (const BwMeshSocket& sock : parsed.sockets) {
        if (sock.boneIndex < 0 || static_cast<uint32_t>(sock.boneIndex) >= hdr.boneCount) {
            SetError(outError, "bwmesh socket boneIndex out of range");
            return false;
        }
        if (!AllFinite(sock.localOffsetMatrix, 16u)) {
            SetError(outError, "bwmesh socket localOffsetMatrix contains non-finite float");
            return false;
        }
    }

    out = std::move(parsed);
    return true;
}

bool LoadBwSkinnedMeshFromFile(
    const std::wstring& path,
    BwSkinnedMesh& out,
    std::string* outError
) {
    out = BwSkinnedMesh{};
    std::vector<uint8_t> bytes;
    if (!ReadFileToBytes(path, kBwCharMaxFileBytes, bytes, outError)) {
        return false;
    }
    return LoadBwSkinnedMesh(bytes.data(), bytes.size(), out, outError);
}

bool LoadBwAnimBank(
    const void* data,
    size_t size,
    BwAnimBank& out,
    std::string* outError
) {
    out = BwAnimBank{};
    if (!data || size < sizeof(BwAnimBankHeader)) {
        SetError(outError, "bwanim buffer is null or smaller than header");
        return false;
    }
    if (size > kBwCharMaxFileBytes) {
        SetError(outError, "bwanim buffer exceeds maximum allowed size");
        return false;
    }

    const auto* bytes = static_cast<const uint8_t*>(data);
    BwAnimBankHeader hdr{};
    std::memcpy(&hdr, bytes, sizeof(hdr));

    if (hdr.magic != kBwAnimBankMagic) {
        SetError(outError, "bwanim invalid magic");
        return false;
    }
    if (hdr.version != kBwAnimBankVersion) {
        SetError(outError, "bwanim unsupported version");
        return false;
    }
    if (hdr.boneCount == 0u || hdr.boneCount > kBwCharMaxBones) {
        SetError(outError, "bwanim boneCount must be in [1, 64]");
        return false;
    }
    if (hdr.clipCount == 0u) {
        SetError(outError, "bwanim clipCount must be >= 1");
        return false;
    }

    const uint64_t clipBytes = static_cast<uint64_t>(hdr.clipCount) * sizeof(BwAnimClipDesc);
    const uint64_t keysOffset = static_cast<uint64_t>(sizeof(BwAnimBankHeader)) + clipBytes;
    if (keysOffset > static_cast<uint64_t>(size)) {
        SetError(outError, "bwanim clip table truncated or count overflow");
        return false;
    }

    const uint64_t remainingKeyBytes = static_cast<uint64_t>(size) - keysOffset;
    if (remainingKeyBytes == 0u || (remainingKeyBytes % sizeof(BwBoneTransform)) != 0u) {
        SetError(outError, "bwanim keyframe payload empty or misaligned");
        return false;
    }
    const uint64_t keyCount = remainingKeyBytes / sizeof(BwBoneTransform);

    BwAnimBank parsed{};
    parsed.boneCount = hdr.boneCount;
    parsed.clips.resize(hdr.clipCount);
    std::memcpy(parsed.clips.data(), bytes + sizeof(BwAnimBankHeader), static_cast<size_t>(clipBytes));

    parsed.clipIndexByStem.reserve(hdr.clipCount);
    for (uint32_t i = 0u; i < hdr.clipCount; ++i) {
        BwAnimClipDesc& clip = parsed.clips[i];
        if (clip.stemHash == 0u) {
            SetError(outError, "bwanim clip stemHash must be non-zero");
            return false;
        }
        if (clip.frameCount == 0u) {
            SetError(outError, "bwanim clip frameCount must be >= 1");
            return false;
        }
        if (!std::isfinite(clip.fps) || clip.fps < 0.0f) {
            SetError(outError, "bwanim clip fps must be finite and non-negative");
            return false;
        }
        if (clip.fps == 0.0f) {
            clip.fps = kBwCharDefaultAnimFps;
        }

        const uint64_t clipKeys =
            static_cast<uint64_t>(clip.frameCount) * static_cast<uint64_t>(hdr.boneCount);
        const uint64_t clipEndKey = static_cast<uint64_t>(clip.firstKeyOffset) + clipKeys;
        if (clipEndKey > keyCount) {
            SetError(outError, "bwanim clip keyframe range exceeds payload bounds");
            return false;
        }
        if (!parsed.clipIndexByStem.emplace(clip.stemHash, i).second) {
            SetError(outError, "bwanim duplicate clip stemHash");
            return false;
        }
    }

    parsed.keys.resize(static_cast<size_t>(keyCount));
    std::memcpy(parsed.keys.data(), bytes + static_cast<size_t>(keysOffset), static_cast<size_t>(remainingKeyBytes));

    for (const BwBoneTransform& tr : parsed.keys) {
        if (!AllFinite(tr.pos, 3u) || !AllFinite(tr.rot, 4u) || !AllFinite(tr.scale, 3u)) {
            SetError(outError, "bwanim keyframe transform contains non-finite float");
            return false;
        }
    }

    out = std::move(parsed);
    return true;
}

bool LoadBwAnimBankFromFile(
    const std::wstring& path,
    BwAnimBank& out,
    std::string* outError
) {
    out = BwAnimBank{};
    std::vector<uint8_t> bytes;
    if (!ReadFileToBytes(path, kBwCharMaxFileBytes, bytes, outError)) {
        return false;
    }
    return LoadBwAnimBank(bytes.data(), bytes.size(), out, outError);
}

BwMat4 BwMat4Identity() noexcept {
    BwMat4 out{};
    out.m[0] = 1.0f;
    out.m[5] = 1.0f;
    out.m[10] = 1.0f;
    out.m[15] = 1.0f;
    return out;
}

BwMat4 BwMat4Multiply(const BwMat4& a, const BwMat4& b) noexcept {
    BwMat4 out{};
    for (int r = 0; r < 4; ++r) {
        const float a0 = a.m[r * 4 + 0];
        const float a1 = a.m[r * 4 + 1];
        const float a2 = a.m[r * 4 + 2];
        const float a3 = a.m[r * 4 + 3];
        out.m[r * 4 + 0] = a0 * b.m[0] + a1 * b.m[4] + a2 * b.m[8] + a3 * b.m[12];
        out.m[r * 4 + 1] = a0 * b.m[1] + a1 * b.m[5] + a2 * b.m[9] + a3 * b.m[13];
        out.m[r * 4 + 2] = a0 * b.m[2] + a1 * b.m[6] + a2 * b.m[10] + a3 * b.m[14];
        out.m[r * 4 + 3] = a0 * b.m[3] + a1 * b.m[7] + a2 * b.m[11] + a3 * b.m[15];
    }
    return out;
}

void BwQuatNormalize(const float in[4], float out[4]) noexcept {
    const float x = in[0];
    const float y = in[1];
    const float z = in[2];
    const float w = in[3];
    const float lenSq = x * x + y * y + z * z + w * w;
    if (!std::isfinite(lenSq) || lenSq <= 1e-16f) {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 0.0f;
        out[3] = 1.0f;
        return;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    out[0] = x * invLen;
    out[1] = y * invLen;
    out[2] = z * invLen;
    out[3] = w * invLen;
}

void BwQuatSlerp(const float a[4], const float b[4], float t, float out[4]) noexcept {
    float qa[4];
    float qb[4];
    BwQuatNormalize(a, qa);
    BwQuatNormalize(b, qb);

    const float u = std::clamp(t, 0.0f, 1.0f);
    float dot = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
    if (dot < 0.0f) {
        dot = -dot;
        qb[0] = -qb[0];
        qb[1] = -qb[1];
        qb[2] = -qb[2];
        qb[3] = -qb[3];
    }

    dot = std::clamp(dot, 0.0f, 1.0f);
    if (dot > 0.9995f) {
        const float tmp[4] = {
            qa[0] + (qb[0] - qa[0]) * u,
            qa[1] + (qb[1] - qa[1]) * u,
            qa[2] + (qb[2] - qa[2]) * u,
            qa[3] + (qb[3] - qa[3]) * u,
        };
        BwQuatNormalize(tmp, out);
        return;
    }

    const float theta = std::acos(dot);
    const float sinTheta = std::sin(theta);
    const float w0 = std::sin((1.0f - u) * theta) / sinTheta;
    const float w1 = std::sin(u * theta) / sinTheta;
    const float tmp[4] = {
        qa[0] * w0 + qb[0] * w1,
        qa[1] * w0 + qb[1] * w1,
        qa[2] * w0 + qb[2] * w1,
        qa[3] * w0 + qb[3] * w1,
    };
    BwQuatNormalize(tmp, out);
}

BwMat4 BwMat4FromTrs(const float pos[3], const float rot[4], const float scale[3]) noexcept {
    float q[4];
    BwQuatNormalize(rot, q);
    const float x = q[0];
    const float y = q[1];
    const float z = q[2];
    const float w = q[3];

    const float xx = x * x;
    const float yy = y * y;
    const float zz = z * z;
    const float xy = x * y;
    const float xz = x * z;
    const float yz = y * z;
    const float wx = w * x;
    const float wy = w * y;
    const float wz = w * z;

    // Row-vector 3x3 rotation rows for v' = q * (v, 0) * conj(q), scaled by (sx, sy, sz).
    const float sx = scale[0];
    const float sy = scale[1];
    const float sz = scale[2];

    BwMat4 out{};
    out.m[0] = (1.0f - 2.0f * (yy + zz)) * sx;
    out.m[1] = (2.0f * (xy + wz)) * sx;
    out.m[2] = (2.0f * (xz - wy)) * sx;
    out.m[3] = 0.0f;

    out.m[4] = (2.0f * (xy - wz)) * sy;
    out.m[5] = (1.0f - 2.0f * (xx + zz)) * sy;
    out.m[6] = (2.0f * (yz + wx)) * sy;
    out.m[7] = 0.0f;

    out.m[8] = (2.0f * (xz + wy)) * sz;
    out.m[9] = (2.0f * (yz - wx)) * sz;
    out.m[10] = (1.0f - 2.0f * (xx + yy)) * sz;
    out.m[11] = 0.0f;

    out.m[12] = pos[0];
    out.m[13] = pos[1];
    out.m[14] = pos[2];
    out.m[15] = 1.0f;
    return out;
}

void BwTransformPointRowVector(const float p[3], const BwMat4& m, float out[3]) noexcept {
    const float x = p[0];
    const float y = p[1];
    const float z = p[2];
    out[0] = x * m.m[0] + y * m.m[4] + z * m.m[8] + m.m[12];
    out[1] = x * m.m[1] + y * m.m[5] + z * m.m[9] + m.m[13];
    out[2] = x * m.m[2] + y * m.m[6] + z * m.m[10] + m.m[14];
}

float ResolveClipRangeFrame(
    float startFrame,
    float endFrame,
    float elapsedSec,
    float fps,
    bool loop
) noexcept {
    if (!std::isfinite(startFrame)) {
        return 0.0f;
    }
    if (!std::isfinite(endFrame) || !std::isfinite(elapsedSec) || !std::isfinite(fps) || fps <= 0.0f) {
        return startFrame;
    }

    const float span = endFrame - startFrame;
    const float absSpan = std::fabs(span);
    if (absSpan < 1e-6f) {
        return startFrame;
    }

    const float dir = (span >= 0.0f) ? 1.0f : -1.0f;
    const float deltaFrames = elapsedSec * fps;

    if (loop) {
        float wrapped = std::fmod(deltaFrames, absSpan);
        if (wrapped < 0.0f) {
            wrapped += absSpan;
        }
        if (wrapped >= absSpan || !std::isfinite(wrapped)) {
            wrapped = 0.0f;
        }
        return startFrame + dir * wrapped;
    }

    const float clamped = std::clamp(deltaFrames, 0.0f, absSpan);
    return startFrame + dir * clamped;
}

void BwCharPoseEvaluator::SetCrossfadeDurationSec(float seconds) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!std::isfinite(seconds)) {
        crossfadeDurationSec_ = kBwCharDefaultCrossfadeSec;
        return;
    }
    crossfadeDurationSec_ = std::clamp(seconds, kBwCharMinCrossfadeSec, kBwCharMaxCrossfadeSec);
}

float BwCharPoseEvaluator::GetCrossfadeDurationSec() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return crossfadeDurationSec_;
}

void BwCharPoseEvaluator::SetStaleEntryTimeoutSec(double seconds) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!std::isfinite(seconds) || seconds < 0.1) {
        staleEntryTimeoutSec_ = kBwCharDefaultStaleTimeoutSec;
        return;
    }
    staleEntryTimeoutSec_ = seconds;
}

double BwCharPoseEvaluator::GetStaleEntryTimeoutSec() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return staleEntryTimeoutSec_;
}

void BwCharPoseEvaluator::MaybeAutoSweepLocked(double nowTimeSec) {
    if (!std::isfinite(nowTimeSec) || entities_.empty()) {
        return;
    }
    if (!hasSweepTime_) {
        hasSweepTime_ = true;
        lastSweepTimeSec_ = nowTimeSec;
        return;
    }
    if (nowTimeSec < lastSweepTimeSec_) {
        // Clock reset/rewind: clear stale entries safely.
        entities_.clear();
        lastSweepTimeSec_ = nowTimeSec;
        return;
    }
    if ((nowTimeSec - lastSweepTimeSec_) < (staleEntryTimeoutSec_ * 0.5)) {
        return;
    }
    lastSweepTimeSec_ = nowTimeSec;
    for (auto it = entities_.begin(); it != entities_.end(); ) {
        if ((nowTimeSec - it->second.lastSeenTimeSec) > staleEntryTimeoutSec_) {
            it = entities_.erase(it);
        } else {
            ++it;
        }
    }
}

void BwCharPoseEvaluator::EvaluateLocalPoseLocked(
    const BwSkinnedMesh& mesh,
    const BwAnimBank* animBank,
    const BwCharPoseRequest& request,
    std::array<BwBoneTransform, kBwCharMaxBones>& outLocalPose,
    bool& outCrossfading,
    float& outCrossfadeAlpha
) {
    const uint32_t boneCount = static_cast<uint32_t>(mesh.bones.size());
    std::array<BwBoneTransform, kBwCharMaxBones> targetPose{};

    const BwAnimClipDesc* clip = nullptr;
    if (animBank && animBank->boneCount == boneCount && request.animStemHash != 0u) {
        clip = animBank->FindClip(request.animStemHash);
    }

    if (clip) {
        float sampleFrame = request.floatFrame;
        if (request.useFrameRange) {
            const float fps = (request.overrideFps > 0.0f && std::isfinite(request.overrideFps))
                ? request.overrideFps
                : clip->fps;
            sampleFrame = ResolveClipRangeFrame(
                request.startFrame,
                request.endFrame,
                request.clipTimeSec,
                fps,
                request.loop
            );
        }

        uint32_t f0 = 0u;
        uint32_t f1 = 0u;
        float alpha = 0.0f;
        SampleClipFrames(clip->frameCount, sampleFrame, request.loop, f0, f1, alpha);

        const size_t base0 = static_cast<size_t>(clip->firstKeyOffset) +
                             static_cast<size_t>(f0) * static_cast<size_t>(boneCount);
        const size_t base1 = static_cast<size_t>(clip->firstKeyOffset) +
                             static_cast<size_t>(f1) * static_cast<size_t>(boneCount);

        if (f0 == f1 || alpha <= 1e-6f) {
            for (uint32_t b = 0u; b < boneCount; ++b) {
                targetPose[b] = animBank->keys[base0 + b];
                BwQuatNormalize(targetPose[b].rot, targetPose[b].rot);
            }
        } else {
            for (uint32_t b = 0u; b < boneCount; ++b) {
                targetPose[b] = BlendBoneTransform(
                    animBank->keys[base0 + b],
                    animBank->keys[base1 + b],
                    alpha
                );
            }
        }
    } else {
        FillBindPose(mesh, targetPose);
    }

    outCrossfading = false;
    outCrossfadeAlpha = 1.0f;

    if (request.entityKey == 0u || !std::isfinite(request.evalTimeSec)) {
        outLocalPose = targetPose;
        return;
    }

    MaybeAutoSweepLocked(request.evalTimeSec);

    auto [it, inserted] = entities_.try_emplace(request.entityKey);
    EntityPoseCache& cache = it->second;

    if (inserted || cache.boneCount != boneCount) {
        cache.currentAnimStemHash = request.animStemHash;
        cache.boneCount = boneCount;
        cache.lastPose = targetPose;
        cache.blendFromPose = targetPose;
        cache.blendStartTimeSec = request.evalTimeSec;
        cache.blending = false;
        cache.lastSeenTimeSec = request.evalTimeSec;
        outLocalPose = targetPose;
        return;
    }

    if (cache.currentAnimStemHash != request.animStemHash) {
        cache.blendFromPose = cache.lastPose;
        cache.currentAnimStemHash = request.animStemHash;
        cache.blendStartTimeSec = request.evalTimeSec;
        cache.blending = true;
    }

    if (cache.blending) {
        const double elapsed = request.evalTimeSec - cache.blendStartTimeSec;
        if (elapsed < 0.0 || (elapsed + 1e-6) >= static_cast<double>(crossfadeDurationSec_)) {
            cache.blending = false;
            outLocalPose = targetPose;
            outCrossfading = false;
            outCrossfadeAlpha = 1.0f;
        } else {
            const float alpha = std::clamp(
                static_cast<float>(elapsed / static_cast<double>(crossfadeDurationSec_)),
                0.0f,
                1.0f
            );
            for (uint32_t b = 0u; b < boneCount; ++b) {
                outLocalPose[b] = BlendBoneTransform(cache.blendFromPose[b], targetPose[b], alpha);
                // Retail soa.exe (Y2KKIChar_Script::StartAnim) atomically stitches rootNode->localMatrix
                // by (M_van_old - M_van_new) on the exact frame the clip changes. Crossfading Bone 0
                // (root) translation double-counts the prior clip's root displacement and causes 2-6 m
                // teleports on stop/shoot/boarding transitions. Snap root translation immediately while
                // keeping smooth crossfade on root rotation/scale and all child bones (Hips, spine, limbs).
                if (mesh.bones[b].parentIndex < 0) {
                    std::memcpy(outLocalPose[b].pos, targetPose[b].pos, sizeof(outLocalPose[b].pos));
                }
            }
            outCrossfading = true;
            outCrossfadeAlpha = alpha;
        }
    } else {
        outLocalPose = targetPose;
    }

    cache.lastPose = outLocalPose;
    cache.lastSeenTimeSec = request.evalTimeSec;
}

bool BwCharPoseEvaluator::EvaluatePose(
    const BwSkinnedMesh& mesh,
    const BwAnimBank* animBank,
    const BwCharPoseRequest& request,
    BwCharPoseResult& outResult
) {
    outResult = BwCharPoseResult{};
    const size_t boneCount = mesh.bones.size();
    if (boneCount == 0u || boneCount > kBwCharMaxBones) {
        return false;
    }

    std::array<BwBoneTransform, kBwCharMaxBones> localPose{};
    bool crossfading = false;
    float crossfadeAlpha = 1.0f;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        EvaluateLocalPoseLocked(mesh, animBank, request, localPose, crossfading, crossfadeAlpha);
    }

    const uint32_t count = static_cast<uint32_t>(boneCount);
    outResult.boneCount = count;
    outResult.crossfading = crossfading;
    outResult.crossfadeAlpha = crossfadeAlpha;

    ComputeModelBoneMatrices(mesh, localPose, count - 1u, outResult.modelBoneMatrices);

    for (uint32_t b = 0u; b < count; ++b) {
        BwMat4 invBind{};
        std::memcpy(invBind.m, mesh.bones[b].invBindMatrix, sizeof(invBind.m));
        outResult.skinMatrices[b] = BwMat4Multiply(invBind, outResult.modelBoneMatrices[b]);
    }

    outResult.weaponRightSocket = BwMat4Identity();
    outResult.weaponLeftSocket = BwMat4Identity();
    outResult.middleSocket = BwMat4Identity();

    for (const BwMeshSocket& sock : mesh.sockets) {
        if (sock.boneIndex < 0 || static_cast<uint32_t>(sock.boneIndex) >= count) {
            continue;
        }
        BwMat4 localOffset{};
        std::memcpy(localOffset.m, sock.localOffsetMatrix, sizeof(localOffset.m));
        const BwMat4 socketMat = BwMat4Multiply(
            localOffset,
            outResult.modelBoneMatrices[static_cast<size_t>(sock.boneIndex)]
        );
        if (sock.socketId == static_cast<uint32_t>(BwCharSocketId::WeaponRight)) {
            outResult.weaponRightSocket = socketMat;
            outResult.hasWeaponRightSocket = true;
        } else if (sock.socketId == static_cast<uint32_t>(BwCharSocketId::WeaponLeft)) {
            outResult.weaponLeftSocket = socketMat;
            outResult.hasWeaponLeftSocket = true;
        } else if (sock.socketId == static_cast<uint32_t>(BwCharSocketId::Middle)) {
            outResult.middleSocket = socketMat;
            outResult.hasMiddleSocket = true;
        }
    }

    return true;
}

bool BwCharPoseEvaluator::EvaluateSocket(
    const BwSkinnedMesh& mesh,
    const BwAnimBank* animBank,
    const BwCharPoseRequest& request,
    uint32_t socketId,
    BwMat4& outSocketMatrix
) {
    outSocketMatrix = BwMat4Identity();
    const size_t boneCount = mesh.bones.size();
    if (boneCount == 0u || boneCount > kBwCharMaxBones) {
        return false;
    }

    const BwMeshSocket* sock = mesh.FindSocket(socketId);
    if (!sock || sock->boneIndex < 0 || static_cast<uint32_t>(sock->boneIndex) >= boneCount) {
        return false;
    }

    std::array<BwBoneTransform, kBwCharMaxBones> localPose{};
    bool crossfading = false;
    float crossfadeAlpha = 1.0f;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        EvaluateLocalPoseLocked(mesh, animBank, request, localPose, crossfading, crossfadeAlpha);
    }

    std::array<BwMat4, kBwCharMaxBones> modelMatrices{};
    ComputeModelBoneMatrices(mesh, localPose, static_cast<uint32_t>(sock->boneIndex), modelMatrices);

    BwMat4 localOffset{};
    std::memcpy(localOffset.m, sock->localOffsetMatrix, sizeof(localOffset.m));
    outSocketMatrix = BwMat4Multiply(localOffset, modelMatrices[static_cast<size_t>(sock->boneIndex)]);
    return true;
}

size_t BwCharPoseEvaluator::SweepStaleEntries(double nowTimeSec) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!std::isfinite(nowTimeSec)) {
        return 0u;
    }
    size_t removed = 0u;
    for (auto it = entities_.begin(); it != entities_.end(); ) {
        if ((nowTimeSec - it->second.lastSeenTimeSec) > staleEntryTimeoutSec_ ||
            nowTimeSec < it->second.lastSeenTimeSec) {
            it = entities_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    hasSweepTime_ = true;
    lastSweepTimeSec_ = nowTimeSec;
    return removed;
}

void BwCharPoseEvaluator::Reset() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    entities_.clear();
    lastSweepTimeSec_ = 0.0;
    hasSweepTime_ = false;
}

size_t BwCharPoseEvaluator::GetCachedEntityCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return entities_.size();
}

} // namespace bw
