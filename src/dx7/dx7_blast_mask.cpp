#include "dx7/dx7_blast_mask.h"

#include "common/bw_logger.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>

namespace bw::dx7 {

namespace {

template <typename T>
void SafeReleaseBlast(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool IsValidMapBound(float v) noexcept {
    return std::isfinite(v) && v >= kMinBlastMapBound && v <= kMaxBlastMapBound;
}

uint32_t HashU32(uint32_t x) noexcept {
    x ^= x >> 16u;
    x *= 0x7FEB352Du;
    x ^= x >> 15u;
    x *= 0x846CA68Bu;
    x ^= x >> 16u;
    return x;
}

float HashToSigned(uint32_t h) noexcept {
    return (static_cast<float>(h & 0x00FFFFFFu) * (1.0f / 8388607.5f)) - 1.0f;
}

// Smooth seam-free periodic 1D angular value noise over [0, 2*pi).
float PeriodicAngularNoise(float angleRad, uint32_t seed, uint32_t buckets) noexcept {
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kTwoPi = 6.28318530717958647692f;
    float u = (angleRad + kPi) / kTwoPi;
    u -= std::floor(u);
    const float pos = u * static_cast<float>(buckets);
    const uint32_t i0 = static_cast<uint32_t>(pos) % buckets;
    const uint32_t i1 = (i0 + 1u) % buckets;
    const float f = pos - std::floor(pos);
    const float t = f * f * (3.0f - 2.0f * f);
    const float v0 = HashToSigned(HashU32(seed ^ (i0 * 0x9E3779B1u)));
    const float v1 = HashToSigned(HashU32(seed ^ (i1 * 0x9E3779B1u)));
    return v0 + (v1 - v0) * t;
}

// Smooth deterministic 2D spatial value noise in [-1, +1].
float SpatialValueNoise(float x, float y, uint32_t seed) noexcept {
    const float fx = std::floor(x);
    const float fy = std::floor(y);
    const int ix = static_cast<int>(fx);
    const int iy = static_cast<int>(fy);
    const float tx = x - fx;
    const float ty = y - fy;
    const float ux = tx * tx * (3.0f - 2.0f * tx);
    const float uy = ty * ty * (3.0f - 2.0f * ty);

    auto cell = [seed](int cx, int cy) noexcept -> float {
        const uint32_t h =
            static_cast<uint32_t>(cx) * 374761393u +
            static_cast<uint32_t>(cy) * 668265263u +
            seed * 2246822519u;
        return HashToSigned(HashU32(h));
    };

    const float a = cell(ix, iy);
    const float b = cell(ix + 1, iy);
    const float c = cell(ix, iy + 1);
    const float d = cell(ix + 1, iy + 1);
    const float ab = a + (b - a) * ux;
    const float cd = c + (d - c) * ux;
    return ab + (cd - ab) * uy;
}

constexpr std::array<uint32_t, 256> BuildCrc32Table() noexcept {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0u; i < 256u; ++i) {
        uint32_t c = i;
        for (uint32_t bit = 0u; bit < 8u; ++bit) {
            c = ((c & 1u) != 0u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
        }
        table[i] = c;
    }
    return table;
}

constexpr std::array<uint32_t, 256> kCrc32Table = BuildCrc32Table();

bool WriteAllBytes(HANDLE hFile, const uint8_t* data, size_t size) noexcept {
    size_t offset = 0u;
    while (offset < size) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - offset, 0x40000000u));
        DWORD written = 0u;
        if (!WriteFile(hFile, data + offset, chunk, &written, nullptr) || written == 0u) {
            return false;
        }
        offset += written;
    }
    return true;
}

bool ReadAllBytes(HANDLE hFile, uint8_t* data, size_t size) noexcept {
    size_t offset = 0u;
    while (offset < size) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - offset, 0x40000000u));
        DWORD readBytes = 0u;
        if (!ReadFile(hFile, data + offset, chunk, &readBytes, nullptr) || readBytes == 0u) {
            return false;
        }
        offset += readBytes;
    }
    return true;
}

} // namespace

uint32_t ComputeCrc32(const uint8_t* data, size_t size) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    if (data && size > 0u) {
        for (size_t i = 0u; i < size; ++i) {
            crc = kCrc32Table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8u);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

void EncodePackBitsRle(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outEncoded) {
    outEncoded.clear();
    if (!src || srcSize == 0u) {
        return;
    }

    outEncoded.reserve(std::min<size_t>(srcSize, 65536u));
    size_t i = 0u;
    while (i < srcSize) {
        const uint8_t val = src[i];
        size_t runLen = 1u;
        const size_t maxRun = std::min<size_t>(129u, srcSize - i);
        while (runLen < maxRun && src[i + runLen] == val) {
            ++runLen;
        }

        const bool useRepeat =
            (runLen >= 3u) ||
            (runLen == 2u && (i + 2u == srcSize || (i + 3u < srcSize && src[i + 2u] == src[i + 3u])));

        if (useRepeat) {
            outEncoded.push_back(static_cast<uint8_t>(257u - runLen));
            outEncoded.push_back(val);
            i += runLen;
            continue;
        }

        const size_t litStart = i;
        const size_t litLimit = std::min<size_t>(srcSize, litStart + 128u);
        size_t j = litStart + 1u;
        while (j < litLimit) {
            if (j + 2u < srcSize && src[j] == src[j + 1u] && src[j] == src[j + 2u]) {
                break;
            }
            ++j;
        }
        const size_t litLen = j - litStart;
        outEncoded.push_back(static_cast<uint8_t>(litLen - 1u));
        outEncoded.insert(outEncoded.end(), src + litStart, src + j);
        i = j;
    }
}

bool DecodePackBitsRle(const uint8_t* src, size_t srcSize, uint8_t* dst, size_t expectedDstSize) noexcept {
    if (expectedDstSize == 0u) {
        return srcSize == 0u;
    }
    if (!src || !dst) {
        return false;
    }

    size_t inPos = 0u;
    size_t outPos = 0u;
    while (inPos < srcSize) {
        const uint8_t ctrl = src[inPos++];
        if (ctrl < 128u) {
            const size_t count = static_cast<size_t>(ctrl) + 1u;
            if (count > (srcSize - inPos) || count > (expectedDstSize - outPos)) {
                return false;
            }
            std::memcpy(dst + outPos, src + inPos, count);
            inPos += count;
            outPos += count;
        } else {
            const size_t count = 257u - static_cast<size_t>(ctrl);
            if (inPos >= srcSize || count > (expectedDstSize - outPos)) {
                return false;
            }
            const uint8_t val = src[inPos++];
            std::memset(dst + outPos, val, count);
            outPos += count;
        }
    }

    return (inPos == srcSize) && (outPos == expectedDstSize);
}

Dx7BlastMask::Dx7BlastMask()
    : grid_(kBlastMaskTexelCount, 0u) {}

Dx7BlastMask::~Dx7BlastMask() {
    ReleaseGpuResources();
}

void Dx7BlastMask::SetMapBoundsLocked(float worldWidth, float worldHeight) noexcept {
    if (!IsValidMapBound(worldWidth) || !IsValidMapBound(worldHeight)) {
        return;
    }
    if (worldWidth_ > 0.0f && worldHeight_ > 0.0f &&
        (std::fabs(worldWidth - worldWidth_) > 0.5f || std::fabs(worldHeight - worldHeight_) > 0.5f)) {
        if (grid_.size() == kBlastMaskTexelCount) {
            std::fill(grid_.begin(), grid_.end(), uint8_t{0});
        }
        hasAnyBurn_ = false;
        dirtyValid_ = false;
        gpuFullDirty_ = true;
    }
    worldWidth_ = worldWidth;
    worldHeight_ = worldHeight;
}

void Dx7BlastMask::SetMapBounds(float worldWidth, float worldHeight) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    SetMapBoundsLocked(worldWidth, worldHeight);
}

bool Dx7BlastMask::GetMapBounds(float& outWorldWidth, float& outWorldHeight) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    outWorldWidth = worldWidth_;
    outWorldHeight = worldHeight_;
    return IsValidMapBound(worldWidth_) && IsValidMapBound(worldHeight_);
}

bool Dx7BlastMask::StampCircleLocked(const BwDx7BlastStamp& stamp) noexcept {
    if (grid_.size() != kBlastMaskTexelCount ||
        !IsValidMapBound(worldWidth_) || !IsValidMapBound(worldHeight_)) {
        return false;
    }
    if (!std::isfinite(stamp.pos[0]) || !std::isfinite(stamp.pos[1]) ||
        !std::isfinite(stamp.radius) || stamp.radius <= 0.0f ||
        !std::isfinite(stamp.strength) || stamp.strength <= 0.0f) {
        return false;
    }

    const float clampedStrength = std::clamp(stamp.strength, 0.0f, 1.0f);
    const float maxBlastRadius = std::max(worldWidth_, worldHeight_) * 2.0f;
    const float clampedRadius = std::clamp(stamp.radius, 0.0f, maxBlastRadius);
    const float sx = static_cast<float>(kBlastMaskSize) / worldWidth_;
    const float sy = static_cast<float>(kBlastMaskSize) / worldHeight_;
    const float invSx = worldWidth_ / static_cast<float>(kBlastMaskSize);
    const float invSy = worldHeight_ / static_cast<float>(kBlastMaskSize);

    const float cx = stamp.pos[0] * sx;
    const float cy = stamp.pos[1] * sy;
    const float padX = clampedRadius * sx * 1.22f + 1.0f;
    const float padY = clampedRadius * sy * 1.22f + 1.0f;

    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(padX) || !std::isfinite(padY)) {
        return false;
    }

    if ((cx + padX) < 0.0f || (cx - padX) >= static_cast<float>(kBlastMaskSize) ||
        (cy + padY) < 0.0f || (cy - padY) >= static_cast<float>(kBlastMaskSize)) {
        return true;
    }

    const float maxTexelF = static_cast<float>(kBlastMaskSize - 1u);
    const int minX = static_cast<int>(std::clamp(std::floor(cx - padX), 0.0f, maxTexelF));
    const int maxX = static_cast<int>(std::clamp(std::ceil(cx + padX), 0.0f, maxTexelF));
    const int minY = static_cast<int>(std::clamp(std::floor(cy - padY), 0.0f, maxTexelF));
    const int maxY = static_cast<int>(std::clamp(std::ceil(cy + padY), 0.0f, maxTexelF));

    bool wroteAny = false;
    uint32_t wMinX = kBlastMaskSize;
    uint32_t wMinY = kBlastMaskSize;
    uint32_t wMaxX = 0u;
    uint32_t wMaxY = 0u;

    const uint32_t seedAng2 = stamp.seed ^ 0x517CC1B7u;
    const uint32_t seedSpat = stamp.seed ^ 0xA24BAED5u;

    for (int ty = minY; ty <= maxY; ++ty) {
        const float wy = (static_cast<float>(ty) + 0.5f) * invSy;
        const float dy = wy - stamp.pos[1];
        uint8_t* rowPtr = grid_.data() + static_cast<size_t>(ty) * kBlastMaskSize;

        for (int tx = minX; tx <= maxX; ++tx) {
            const float wx = (static_cast<float>(tx) + 0.5f) * invSx;
            const float dx = wx - stamp.pos[0];
            const float distSq = dx * dx + dy * dy;
            const float maxEffR = clampedRadius * 1.18f;
            if (distSq >= maxEffR * maxEffR) {
                continue;
            }

            const float dist = std::sqrt(distSq);
            const float angle = (dist > 1.0e-6f) ? std::atan2(dy, dx) : 0.0f;
            const float angNoise =
                0.65f * PeriodicAngularNoise(angle, stamp.seed, 10u) +
                0.35f * PeriodicAngularNoise(angle, seedAng2, 22u);
            const float spatNoise = SpatialValueNoise(wx * 1.35f, wy * 1.35f, seedSpat);
            const float combined = std::clamp(0.70f * angNoise + 0.30f * spatNoise, -1.0f, 1.0f);
            const float effRadius = clampedRadius * (1.0f + 0.18f * combined);
            if (effRadius <= 1.0e-6f) {
                continue;
            }

            const float normDist = dist / effRadius;
            if (normDist >= 1.0f) {
                continue;
            }

            float profile = 1.0f;
            if (normDist > 0.45f) {
                const float u = (normDist - 0.45f) / 0.55f;
                const float smooth = u * u * (3.0f - 2.0f * u);
                profile = 1.0f - smooth;
            }

            const float valF = std::clamp(profile * clampedStrength, 0.0f, 1.0f);
            const uint8_t val = static_cast<uint8_t>(std::lround(valF * 255.0f));
            if (val == 0u) {
                continue;
            }

            hasAnyBurn_ = true;
            if (val > rowPtr[tx]) {
                rowPtr[tx] = val;
                const uint32_t ux = static_cast<uint32_t>(tx);
                const uint32_t uy = static_cast<uint32_t>(ty);
                if (!wroteAny) {
                    wMinX = wMaxX = ux;
                    wMinY = wMaxY = uy;
                    wroteAny = true;
                } else {
                    wMinX = std::min(wMinX, ux);
                    wMaxX = std::max(wMaxX, ux);
                    wMinY = std::min(wMinY, uy);
                    wMaxY = std::max(wMaxY, uy);
                }
            }
        }
    }

    if (wroteAny && !gpuFullDirty_) {
        if (!dirtyValid_) {
            dirtyMinX_ = wMinX;
            dirtyMaxX_ = wMaxX;
            dirtyMinY_ = wMinY;
            dirtyMaxY_ = wMaxY;
            dirtyValid_ = true;
        } else {
            dirtyMinX_ = std::min(dirtyMinX_, wMinX);
            dirtyMaxX_ = std::max(dirtyMaxX_, wMaxX);
            dirtyMinY_ = std::min(dirtyMinY_, wMinY);
            dirtyMaxY_ = std::max(dirtyMaxY_, wMaxY);
        }
    }

    return true;
}

bool Dx7BlastMask::StampCircle(const BwDx7BlastStamp& stamp) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return StampCircleLocked(stamp);
}

void Dx7BlastMask::ClearLocked() noexcept {
    if (hasAnyBurn_ || dirtyValid_) {
        if (grid_.size() == kBlastMaskTexelCount) {
            std::fill(grid_.begin(), grid_.end(), uint8_t{0});
        }
        hasAnyBurn_ = false;
        dirtyValid_ = false;
        gpuFullDirty_ = true;
    }
}

void Dx7BlastMask::Clear() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    ClearLocked();
}

bool Dx7BlastMask::HasAnyBurn() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return hasAnyBurn_;
}

uint8_t Dx7BlastMask::SampleTexel(uint32_t x, uint32_t y) const noexcept {
    if (x >= kBlastMaskSize || y >= kBlastMaskSize) {
        return 0u;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (grid_.size() != kBlastMaskTexelCount) {
        return 0u;
    }
    return grid_[static_cast<size_t>(y) * kBlastMaskSize + x];
}

bool Dx7BlastMask::SampleWorld(float worldX, float worldY, uint8_t& outValue) const noexcept {
    outValue = 0u;
    std::lock_guard<std::mutex> lock(mutex_);
    if (grid_.size() != kBlastMaskTexelCount ||
        !IsValidMapBound(worldWidth_) || !IsValidMapBound(worldHeight_) ||
        !std::isfinite(worldX) || !std::isfinite(worldY)) {
        return false;
    }
    const float u = worldX / worldWidth_;
    const float v = worldY / worldHeight_;
    if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) {
        return false;
    }
    const uint32_t tx = std::min<uint32_t>(
        static_cast<uint32_t>(std::floor(u * static_cast<float>(kBlastMaskSize))),
        kBlastMaskSize - 1u
    );
    const uint32_t ty = std::min<uint32_t>(
        static_cast<uint32_t>(std::floor(v * static_cast<float>(kBlastMaskSize))),
        kBlastMaskSize - 1u
    );
    outValue = grid_[static_cast<size_t>(ty) * kBlastMaskSize + tx];
    return true;
}

bool Dx7BlastMask::TakeCpuSnapshot(BlastMaskCpuSnapshot& outSnapshot) noexcept {
    outSnapshot = BlastMaskCpuSnapshot{};
    std::lock_guard<std::mutex> lock(mutex_);
    const bool hasBounds = IsValidMapBound(worldWidth_) && IsValidMapBound(worldHeight_);
    if (!hasBounds && !hasAnyBurn_) {
        return false;
    }
    if (hasAnyBurn_ && grid_.size() != kBlastMaskTexelCount) {
        return false;
    }
    outSnapshot.worldWidth = worldWidth_;
    outSnapshot.worldHeight = worldHeight_;
    outSnapshot.hasAnyBurn = hasAnyBurn_;
    if (hasAnyBurn_) {
        outSnapshot.grid.swap(grid_);
    }
    outSnapshot.valid = true;

    worldWidth_ = 0.0f;
    worldHeight_ = 0.0f;
    hasAnyBurn_ = false;
    dirtyValid_ = false;
    gpuFullDirty_ = true;
    return true;
}

bool Dx7BlastMask::AdoptCpuSnapshot(BlastMaskCpuSnapshot& snapshot) noexcept {
    if (!snapshot.valid) {
        return false;
    }
    const bool hasValidBounds =
        IsValidMapBound(snapshot.worldWidth) && IsValidMapBound(snapshot.worldHeight);
    if (!hasValidBounds && !snapshot.hasAnyBurn) {
        return false;
    }
    if (snapshot.hasAnyBurn && snapshot.grid.size() != kBlastMaskTexelCount) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (snapshot.hasAnyBurn) {
            grid_.swap(snapshot.grid);
        } else {
            if (grid_.size() != kBlastMaskTexelCount) {
                return false;
            }
            std::fill(grid_.begin(), grid_.end(), uint8_t{0});
        }
        worldWidth_ = hasValidBounds ? snapshot.worldWidth : 0.0f;
        worldHeight_ = hasValidBounds ? snapshot.worldHeight : 0.0f;
        hasAnyBurn_ = snapshot.hasAnyBurn;
        dirtyValid_ = false;
        gpuFullDirty_ = true;
    }

    snapshot = BlastMaskCpuSnapshot{};
    return true;
}

bool Dx7BlastMask::IsGpuFullDirty() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return gpuFullDirty_;
}

void Dx7BlastMask::ApplyPendingOps(const PendingBlastOps& ops) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ops.hasClear) {
        ClearLocked();
    }
    if (ops.hasBounds) {
        SetMapBoundsLocked(ops.worldWidth, ops.worldHeight);
    }
    for (const BwDx7BlastStamp& stamp : ops.stamps) {
        (void)StampCircleLocked(stamp);
    }
}

bool Dx7BlastMask::DrainBridgeOps() noexcept {
    try {
        PendingBlastOps ops{};
        if (!DrainPendingBlastOps(ops)) {
            return false;
        }
        ApplyPendingOps(ops);
        return true;
    } catch (...) {
        return false;
    }
}

bool Dx7BlastMask::SaveSidecar(const wchar_t* path) {
    if (!path || path[0] == L'\0') {
        return false;
    }

    // Ensure any newly queued bridge ops are reflected in the CPU grid before persisting.
    (void)DrainBridgeOps();

    std::vector<uint8_t> gridCopy;
    float snapW = 0.0f;
    float snapH = 0.0f;
    bool anyBurn = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        anyBurn = hasAnyBurn_;
        snapW = worldWidth_;
        snapH = worldHeight_;
        if (anyBurn && IsValidMapBound(snapW) && IsValidMapBound(snapH)) {
            gridCopy = grid_;
        }
    }

    if (!IsValidMapBound(snapW) || !IsValidMapBound(snapH)) {
        BW_LOG_WARN("Dx7BlastMask::SaveSidecar skipped: invalid map bounds");
        return false;
    }

    if (!anyBurn) {
        if (!DeleteFileW(path)) {
            const DWORD err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
                BW_LOG_WARN(
                    "Dx7BlastMask::SaveSidecar failed to delete stale sidecar (err=%lu)",
                    static_cast<unsigned long>(err)
                );
                return false;
            }
        }
        return true;
    }

    std::vector<uint8_t> payload;
    EncodePackBitsRle(gridCopy.data(), gridCopy.size(), payload);
    if (payload.empty() || payload.size() > kBlastSidecarMaxPayloadBytes) {
        BW_LOG_WARN("Dx7BlastMask::SaveSidecar failed: invalid encoded payload size");
        return false;
    }

    BlastSidecarHeader hdr{};
    hdr.magic = kBlastSidecarMagic;
    hdr.version = kBlastSidecarVersion;
    hdr.width = kBlastMaskSize;
    hdr.height = kBlastMaskSize;
    hdr.worldWidth = snapW;
    hdr.worldHeight = snapH;
    hdr.encoding = kBlastSidecarEncodingPackBits;
    hdr.payloadBytes = static_cast<uint32_t>(payload.size());
    hdr.payloadCrc32 = ComputeCrc32(payload.data(), payload.size());

    const std::wstring tmpPath = std::wstring(path) + L".tmp";
    HANDLE hFile = CreateFileW(
        tmpPath.c_str(),
        GENERIC_WRITE,
        0u,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        BW_LOG_WARN(
            "Dx7BlastMask::SaveSidecar CreateFileW failed (err=%lu)",
            static_cast<unsigned long>(GetLastError())
        );
        return false;
    }

    const bool writeOk =
        WriteAllBytes(hFile, reinterpret_cast<const uint8_t*>(&hdr), sizeof(hdr)) &&
        WriteAllBytes(hFile, payload.data(), payload.size()) &&
        (FlushFileBuffers(hFile) != FALSE);
    CloseHandle(hFile);

    if (!writeOk) {
        DeleteFileW(tmpPath.c_str());
        BW_LOG_WARN("Dx7BlastMask::SaveSidecar write/flush failed");
        return false;
    }

    if (!MoveFileExW(tmpPath.c_str(), path, MOVEFILE_REPLACE_EXISTING)) {
        const DWORD err = GetLastError();
        DeleteFileW(tmpPath.c_str());
        BW_LOG_WARN(
            "Dx7BlastMask::SaveSidecar MoveFileExW failed (err=%lu)",
            static_cast<unsigned long>(err)
        );
        return false;
    }

    return true;
}

bool Dx7BlastMask::LoadSidecar(const wchar_t* path) {
    if (!path || path[0] == L'\0') {
        return false;
    }

    // Consume any pending Clear/Bounds/Stamps queued before LoadMission so they cannot
    // overwrite the loaded grid on the next rendered frame.
    (void)DrainBridgeOps();

    HANDLE hFile = CreateFileW(
        path,
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
            BW_LOG_WARN(
                "Dx7BlastMask::LoadSidecar CreateFileW failed (err=%lu)",
                static_cast<unsigned long>(err)
            );
        }
        return false;
    }

    LARGE_INTEGER fileSizeLi{};
    if (!GetFileSizeEx(hFile, &fileSizeLi) || fileSizeLi.QuadPart < static_cast<LONGLONG>(sizeof(BlastSidecarHeader))) {
        CloseHandle(hFile);
        BW_LOG_WARN("Dx7BlastMask::LoadSidecar rejected truncated sidecar file");
        return false;
    }

    const uint64_t fileSize = static_cast<uint64_t>(fileSizeLi.QuadPart);
    const uint64_t maxFileSize = static_cast<uint64_t>(sizeof(BlastSidecarHeader)) + kBlastSidecarMaxPayloadBytes;
    if (fileSize > maxFileSize) {
        CloseHandle(hFile);
        BW_LOG_WARN("Dx7BlastMask::LoadSidecar rejected oversized sidecar file");
        return false;
    }

    BlastSidecarHeader hdr{};
    if (!ReadAllBytes(hFile, reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr))) {
        CloseHandle(hFile);
        BW_LOG_WARN("Dx7BlastMask::LoadSidecar failed reading sidecar header");
        return false;
    }

    const bool headerValid =
        (hdr.magic == kBlastSidecarMagic) &&
        (hdr.version == kBlastSidecarVersion) &&
        (hdr.width == kBlastMaskSize) &&
        (hdr.height == kBlastMaskSize) &&
        IsValidMapBound(hdr.worldWidth) &&
        IsValidMapBound(hdr.worldHeight) &&
        (hdr.encoding == kBlastSidecarEncodingPackBits) &&
        (hdr.payloadBytes > 0u) &&
        (hdr.payloadBytes <= kBlastSidecarMaxPayloadBytes) &&
        (fileSize == static_cast<uint64_t>(sizeof(BlastSidecarHeader)) + static_cast<uint64_t>(hdr.payloadBytes));

    if (!headerValid) {
        CloseHandle(hFile);
        BW_LOG_WARN("Dx7BlastMask::LoadSidecar rejected invalid sidecar header");
        return false;
    }

    std::vector<uint8_t> payload(hdr.payloadBytes);
    if (!ReadAllBytes(hFile, payload.data(), payload.size())) {
        CloseHandle(hFile);
        BW_LOG_WARN("Dx7BlastMask::LoadSidecar failed reading sidecar payload");
        return false;
    }
    CloseHandle(hFile);

    const uint32_t actualCrc = ComputeCrc32(payload.data(), payload.size());
    if (actualCrc != hdr.payloadCrc32) {
        BW_LOG_WARN(
            "Dx7BlastMask::LoadSidecar CRC-32 mismatch (expected=0x%08X, actual=0x%08X)",
            static_cast<unsigned>(hdr.payloadCrc32),
            static_cast<unsigned>(actualCrc)
        );
        return false;
    }

    std::vector<uint8_t> decoded(kBlastMaskTexelCount, 0u);
    if (!DecodePackBitsRle(payload.data(), payload.size(), decoded.data(), decoded.size())) {
        BW_LOG_WARN("Dx7BlastMask::LoadSidecar rejected corrupt PackBits-RLE stream");
        return false;
    }

    bool anyBurn = false;
    for (uint8_t b : decoded) {
        if (b != 0u) {
            anyBurn = true;
            break;
        }
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        grid_.swap(decoded);
        worldWidth_ = hdr.worldWidth;
        worldHeight_ = hdr.worldHeight;
        hasAnyBurn_ = anyBurn;
        dirtyValid_ = false;
        gpuFullDirty_ = true;
    }

    return true;
}

bool Dx7BlastMask::EnsureGpuResources(ID3D11Device* device) {
    if (!device) {
        return false;
    }
    if (gpuDevice_ == device && tex_ != nullptr && srv_ != nullptr && sampler_ != nullptr && cb_ != nullptr) {
        return true;
    }

    ReleaseGpuResources();

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = kBlastMaskSize;
    texDesc.Height = kBlastMaskSize;
    texDesc.MipLevels = 1u;
    texDesc.ArraySize = 1u;
    texDesc.Format = DXGI_FORMAT_R8_UNORM;
    texDesc.SampleDesc.Count = 1u;
    texDesc.SampleDesc.Quality = 0u;
    texDesc.Usage = D3D11_USAGE_DEFAULT;
    texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    texDesc.CPUAccessFlags = 0u;
    texDesc.MiscFlags = 0u;

    HRESULT hr = device->CreateTexture2D(&texDesc, nullptr, &tex_);
    if (FAILED(hr) || !tex_) {
        BW_LOG_ERROR("Dx7BlastMask CreateTexture2D(1024x1024 R8_UNORM) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_R8_UNORM;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MostDetailedMip = 0u;
    srvDesc.Texture2D.MipLevels = 1u;
    hr = device->CreateShaderResourceView(tex_, &srvDesc, &srv_);
    if (FAILED(hr) || !srv_) {
        BW_LOG_ERROR("Dx7BlastMask CreateShaderResourceView failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_BORDER;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_BORDER;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    sampDesc.MaxAnisotropy = 1u;
    sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampDesc.BorderColor[0] = 0.0f;
    sampDesc.BorderColor[1] = 0.0f;
    sampDesc.BorderColor[2] = 0.0f;
    sampDesc.BorderColor[3] = 0.0f;
    sampDesc.MinLOD = 0.0f;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = device->CreateSamplerState(&sampDesc, &sampler_);
    if (FAILED(hr) || !sampler_) {
        BW_LOG_ERROR("Dx7BlastMask CreateSamplerState failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    const BlastMaskConstants initCb = MakeBlastMaskConstants(0.0f, 0.0f, 0.0f, 0u);
    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(BlastMaskConstants);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_SUBRESOURCE_DATA initCbData{};
    initCbData.pSysMem = &initCb;
    hr = device->CreateBuffer(&cbDesc, &initCbData, &cb_);
    if (FAILED(hr) || !cb_) {
        BW_LOG_ERROR("Dx7BlastMask CreateBuffer(BlastMaskCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    gpuDevice_ = device;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Always mark full dirty on texture creation (including after device reset) so
        // the CPU grid (zeroed or preserved) is uploaded deterministically on next SyncToGpu.
        gpuFullDirty_ = true;
    }
    return true;
}

bool Dx7BlastMask::SyncToGpu(ID3D11Device* device, ID3D11DeviceContext* context) {
    if (!device || !context) {
        return false;
    }
    if (!EnsureGpuResources(device)) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (grid_.size() != kBlastMaskTexelCount) {
        return false;
    }
    if (gpuFullDirty_) {
        context->UpdateSubresource(tex_, 0u, nullptr, grid_.data(), kBlastMaskSize, 0u);
        gpuFullDirty_ = false;
        dirtyValid_ = false;
        ++gpuFullUploads_;
        return true;
    }

    if (dirtyValid_) {
        D3D11_BOX box{};
        box.left = dirtyMinX_;
        box.top = dirtyMinY_;
        box.front = 0u;
        box.right = dirtyMaxX_ + 1u;
        box.bottom = dirtyMaxY_ + 1u;
        box.back = 1u;

        const uint8_t* srcPtr =
            grid_.data() + static_cast<size_t>(dirtyMinY_) * kBlastMaskSize + dirtyMinX_;
        context->UpdateSubresource(tex_, 0u, &box, srcPtr, kBlastMaskSize, 0u);
        dirtyValid_ = false;
        ++gpuDirtyUploads_;
    }

    return true;
}

bool Dx7BlastMask::UpdateConstants(ID3D11DeviceContext* context, const BlastMaskConstants& cb) {
    if (!context || !cb_) {
        return false;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context->Map(cb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        return false;
    }
    std::memcpy(mapped.pData, &cb, sizeof(BlastMaskConstants));
    context->Unmap(cb_, 0u);
    return true;
}

void Dx7BlastMask::ReleaseGpuResources() noexcept {
    SafeReleaseBlast(cb_);
    SafeReleaseBlast(sampler_);
    SafeReleaseBlast(srv_);
    SafeReleaseBlast(tex_);
    gpuDevice_ = nullptr;
}

} // namespace bw::dx7
