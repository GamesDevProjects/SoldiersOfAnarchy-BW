#include "dx7/dx7_assets.h"

#include "common/bw_logger.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <limits>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_TGA
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#include "stb_image.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace bw::dx7 {

namespace {

constexpr size_t kMaxAssetFileBytes = 256u * 1024u * 1024u;

constexpr uint32_t MakeFourCC(char a, char b, char c, char d) noexcept {
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8u) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16u) |
           (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24u);
}

constexpr uint32_t kDdsMagic = MakeFourCC('D', 'D', 'S', ' ');
constexpr uint32_t kFourCcDxt1 = MakeFourCC('D', 'X', 'T', '1');
constexpr uint32_t kFourCcDxt3 = MakeFourCC('D', 'X', 'T', '3');
constexpr uint32_t kFourCcDxt5 = MakeFourCC('D', 'X', 'T', '5');
constexpr uint32_t kFourCcAti2 = MakeFourCC('A', 'T', 'I', '2');
constexpr uint32_t kFourCcBc5u = MakeFourCC('B', 'C', '5', 'U');
constexpr uint32_t kFourCcDx10 = MakeFourCC('D', 'X', '1', '0');

constexpr uint32_t kDdsdMipMapCount = 0x00020000u;
constexpr uint32_t kDdpfAlphaPixels = 0x00000001u;
constexpr uint32_t kDdpfFourCc = 0x00000004u;
constexpr uint32_t kDdpfRgb = 0x00000040u;
constexpr uint32_t kDdsCaps2Cubemap = 0x00000200u;
constexpr uint32_t kDdsCaps2Volume = 0x00200000u;
constexpr uint32_t kDx10ResourceDimTexture2D = 3u;
constexpr uint32_t kDx10MiscTextureCube = 4u;

struct DdsPixelFormat {
    uint32_t dwSize;
    uint32_t dwFlags;
    uint32_t dwFourCC;
    uint32_t dwRGBBitCount;
    uint32_t dwRBitMask;
    uint32_t dwGBitMask;
    uint32_t dwBBitMask;
    uint32_t dwABitMask;
};
static_assert(sizeof(DdsPixelFormat) == 32, "DDS_PIXELFORMAT must be 32 bytes");

struct DdsHeader {
    uint32_t dwSize;
    uint32_t dwFlags;
    uint32_t dwHeight;
    uint32_t dwWidth;
    uint32_t dwPitchOrLinearSize;
    uint32_t dwDepth;
    uint32_t dwMipMapCount;
    uint32_t dwReserved1[11];
    DdsPixelFormat ddspf;
    uint32_t dwCaps;
    uint32_t dwCaps2;
    uint32_t dwCaps3;
    uint32_t dwCaps4;
    uint32_t dwReserved2;
};
static_assert(sizeof(DdsHeader) == 124, "DDS_HEADER must be 124 bytes");

struct DdsHeaderDxt10 {
    uint32_t dxgiFormat;
    uint32_t resourceDimension;
    uint32_t miscFlag;
    uint32_t arraySize;
    uint32_t miscFlags2;
};
static_assert(sizeof(DdsHeaderDxt10) == 20, "DDS_HEADER_DXT10 must be 20 bytes");

template <typename T>
void SafeRelease(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool FileTimeEquals(const FILETIME& a, const FILETIME& b) noexcept {
    return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

uint32_t ComputeMaxMipCount(uint32_t width, uint32_t height) noexcept {
    uint32_t count = 1u;
    uint32_t w = width;
    uint32_t h = height;
    while (w > 1u || h > 1u) {
        w = std::max(1u, w >> 1u);
        h = std::max(1u, h >> 1u);
        ++count;
    }
    return count;
}

bool IsBlockCompressedFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC2_UNORM:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC5_UNORM:
        case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return true;
        default:
            return false;
    }
}

uint32_t BlockBytesForFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
            return 8u;
        case DXGI_FORMAT_BC2_UNORM:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC5_UNORM:
        case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return 16u;
        default:
            return 0u;
    }
}

bool IsUncompressed32BitFormat(DXGI_FORMAT fmt) noexcept {
    return fmt == DXGI_FORMAT_R8G8B8A8_UNORM ||
           fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
           fmt == DXGI_FORMAT_B8G8R8A8_UNORM ||
           fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

bool IsSrgbFormat(DXGI_FORMAT fmt) noexcept {
    return fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
           fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
           fmt == DXGI_FORMAT_BC1_UNORM_SRGB ||
           fmt == DXGI_FORMAT_BC2_UNORM_SRGB ||
           fmt == DXGI_FORMAT_BC3_UNORM_SRGB ||
           fmt == DXGI_FORMAT_BC7_UNORM_SRGB;
}

float SrgbByteToLinear(uint8_t v) noexcept {
    const float s = static_cast<float>(v) / 255.0f;
    if (s <= 0.04045f) {
        return s / 12.92f;
    }
    return std::pow((s + 0.055f) / 1.055f, 2.4f);
}

uint8_t LinearToSrgbByte(float lin) noexcept {
    const float c = std::clamp(lin, 0.0f, 1.0f);
    const float s = (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
    return static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(s * 255.0f)), 0, 255));
}

uint8_t Float01ToByte(float v) noexcept {
    const float c = std::clamp(v, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(c * 255.0f)), 0, 255));
}

float ComputeAlphaCoverage(const DecodedTexture2D::MipSlice& mip, float scale, float ref) noexcept {
    const size_t pixelCount = static_cast<size_t>(mip.width) * static_cast<size_t>(mip.height);
    if (pixelCount == 0u || mip.data.size() < pixelCount * 4u) {
        return 0.0f;
    }
    size_t covered = 0u;
    for (size_t i = 0u; i < pixelCount; ++i) {
        const float a = std::min(1.0f, (static_cast<float>(mip.data[i * 4u + 3u]) / 255.0f) * scale);
        if (a >= ref) {
            ++covered;
        }
    }
    return static_cast<float>(covered) / static_cast<float>(pixelCount);
}

void BuildMipChainAndCoverage(DecodedTexture2D& tex, const TextureLoadOptions& opts) {
    if (!opts.generateMips || tex.mips.size() != 1u || !IsUncompressed32BitFormat(tex.format)) {
        return;
    }

    const uint32_t maxMips = ComputeMaxMipCount(tex.width, tex.height);
    if (maxMips <= 1u) {
        tex.mipCount = 1u;
        return;
    }

    const bool srgbColor = IsSrgbFormat(tex.format);
    tex.mips.reserve(maxMips);

    for (uint32_t m = 1u; m < maxMips; ++m) {
        const DecodedTexture2D::MipSlice& prev = tex.mips[m - 1u];
        DecodedTexture2D::MipSlice next{};
        next.width = std::max(1u, prev.width >> 1u);
        next.height = std::max(1u, prev.height >> 1u);
        next.rowPitch = next.width * 4u;
        next.slicePitch = next.rowPitch * next.height;
        next.data.resize(next.slicePitch);

        for (uint32_t y = 0u; y < next.height; ++y) {
            const uint32_t sy0 = std::min(y * 2u, prev.height - 1u);
            const uint32_t sy1 = std::min(y * 2u + 1u, prev.height - 1u);
            for (uint32_t x = 0u; x < next.width; ++x) {
                const uint32_t sx0 = std::min(x * 2u, prev.width - 1u);
                const uint32_t sx1 = std::min(x * 2u + 1u, prev.width - 1u);

                const uint8_t* taps[4] = {
                    &prev.data[(static_cast<size_t>(sy0) * prev.width + sx0) * 4u],
                    &prev.data[(static_cast<size_t>(sy0) * prev.width + sx1) * 4u],
                    &prev.data[(static_cast<size_t>(sy1) * prev.width + sx0) * 4u],
                    &prev.data[(static_cast<size_t>(sy1) * prev.width + sx1) * 4u],
                };

                float alpha[4]{};
                float alphaSum = 0.0f;
                for (int t = 0; t < 4; ++t) {
                    alpha[t] = static_cast<float>(taps[t][3]) / 255.0f;
                    alphaSum += alpha[t];
                }

                uint8_t* dst = &next.data[(static_cast<size_t>(y) * next.width + x) * 4u];
                for (int c = 0; c < 3; ++c) {
                    float val = 0.0f;
                    if (opts.weightMipsByAlpha && alphaSum > 1e-6f) {
                        float weightedSum = 0.0f;
                        for (int t = 0; t < 4; ++t) {
                            const float ch = srgbColor ? SrgbByteToLinear(taps[t][c])
                                                       : (static_cast<float>(taps[t][c]) / 255.0f);
                            weightedSum += ch * alpha[t];
                        }
                        val = weightedSum / alphaSum;
                    } else {
                        float avgSum = 0.0f;
                        for (int t = 0; t < 4; ++t) {
                            const float ch = srgbColor ? SrgbByteToLinear(taps[t][c])
                                                       : (static_cast<float>(taps[t][c]) / 255.0f);
                            avgSum += ch;
                        }
                        val = avgSum * 0.25f;
                    }
                    dst[c] = srgbColor ? LinearToSrgbByte(val) : Float01ToByte(val);
                }

                dst[3] = Float01ToByte(alphaSum * 0.25f);
            }
        }

        tex.mips.push_back(std::move(next));
    }

    tex.mipCount = static_cast<uint32_t>(tex.mips.size());

    if (opts.preserveAlphaCoverage && tex.mipCount > 1u) {
        const float ref = std::clamp(opts.alphaCoverageRef, 0.01f, 0.99f);
        const float targetCoverage = ComputeAlphaCoverage(tex.mips[0], 1.0f, ref);
        if (targetCoverage > 0.0f && targetCoverage < 1.0f) {
            for (uint32_t m = 1u; m < tex.mipCount; ++m) {
                float lo = 0.5f;
                float hi = 4.0f;
                for (int iter = 0; iter < 10; ++iter) {
                    const float mid = 0.5f * (lo + hi);
                    const float cov = ComputeAlphaCoverage(tex.mips[m], mid, ref);
                    if (cov < targetCoverage) {
                        lo = mid;
                    } else {
                        hi = mid;
                    }
                }
                const float bestScale = 0.5f * (lo + hi);
                auto& mip = tex.mips[m];
                const size_t pixelCount = static_cast<size_t>(mip.width) * static_cast<size_t>(mip.height);
                for (size_t i = 0u; i < pixelCount; ++i) {
                    const float scaled = static_cast<float>(mip.data[i * 4u + 3u]) * bestScale;
                    mip.data[i * 4u + 3u] = static_cast<uint8_t>(
                        std::clamp<int>(static_cast<int>(std::lround(scaled)), 0, 255)
                    );
                }
            }
        }
    }
}

bool NormalizeLogicalKey(std::string_view logicalKey, std::string& outNormalized) {
    outNormalized.clear();
    if (logicalKey.empty()) {
        return false;
    }

    const char first = logicalKey.front();
    const char last = logicalKey.back();
    if (first == '/' || first == '\\' || last == '/' || last == '\\') {
        return false;
    }

    outNormalized.reserve(logicalKey.size());
    size_t segStart = 0u;

    auto validateSegment = [&](std::string_view seg) -> bool {
        if (seg.empty()) {
            return false;
        }
        if (seg == "." || seg == "..") {
            return false;
        }
        if (seg.back() == '.' || seg.back() == ' ') {
            return false;
        }
        return true;
    };

    for (size_t i = 0u; i <= logicalKey.size(); ++i) {
        const bool atEnd = (i == logicalKey.size());
        const char ch = atEnd ? '/' : logicalKey[i];

        if (!atEnd) {
            const unsigned char uch = static_cast<unsigned char>(ch);
            if (uch < 0x20u || ch == ':' || ch == '?' || ch == '*' ||
                ch == '"' || ch == '<' || ch == '>' || ch == '|') {
                return false;
            }
        }

        if (atEnd || ch == '/' || ch == '\\') {
            const std::string_view seg = logicalKey.substr(segStart, i - segStart);
            if (!validateSegment(seg)) {
                return false;
            }
            if (!outNormalized.empty()) {
                outNormalized.push_back('/');
            }
            outNormalized.append(seg.data(), seg.size());
            segStart = i + 1u;
        }
    }

    return !outNormalized.empty();
}

bool Utf8ToWideStrict(const std::string& utf8, std::wstring& outWide) {
    outWide.clear();
    if (utf8.empty()) {
        return false;
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        utf8.data(),
        static_cast<int>(utf8.size()),
        nullptr,
        0
    );
    if (needed <= 0) {
        return false;
    }
    outWide.resize(static_cast<size_t>(needed));
    const int written = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        utf8.data(),
        static_cast<int>(utf8.size()),
        outWide.data(),
        needed
    );
    if (written != needed) {
        outWide.clear();
        return false;
    }
    return true;
}

bool IsRegularFile(const std::wstring& path) noexcept {
    if (path.empty()) {
        return false;
    }
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u;
}

bool QueryFileMeta(const std::wstring& path, FILETIME& outLastWrite, uint64_t& outSize) noexcept {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
        return false;
    }
    outLastWrite = fad.ftLastWriteTime;
    outSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32u) | static_cast<uint64_t>(fad.nFileSizeLow);
    return true;
}

bool ReadFileToMemory(const std::wstring& path, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    HANDLE hFile = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0 ||
        static_cast<uint64_t>(fileSize.QuadPart) > kMaxAssetFileBytes) {
        CloseHandle(hFile);
        return false;
    }

    const size_t totalBytes = static_cast<size_t>(fileSize.QuadPart);
    outBytes.resize(totalBytes);

    size_t totalRead = 0u;
    while (totalRead < totalBytes) {
        const size_t remaining = totalBytes - totalRead;
        const DWORD toRead = static_cast<DWORD>(std::min<size_t>(remaining, 16u * 1024u * 1024u));
        DWORD bytesRead = 0u;
        if (!ReadFile(hFile, outBytes.data() + totalRead, toRead, &bytesRead, nullptr)) {
            CloseHandle(hFile);
            outBytes.clear();
            return false;
        }
        if (bytesRead == 0u) {
            break;
        }
        totalRead += bytesRead;
    }

    CloseHandle(hFile);
    if (totalRead != totalBytes) {
        outBytes.clear();
        return false;
    }
    return true;
}

bool UploadDecodedTextureToD3D11(
    ID3D11Device* device,
    const DecodedTexture2D& decoded,
    ID3D11Texture2D*& outTex,
    ID3D11ShaderResourceView*& outSrv
) {
    outTex = nullptr;
    outSrv = nullptr;

    if (!device || decoded.width == 0u || decoded.height == 0u ||
        decoded.mipCount == 0u || decoded.mips.size() != decoded.mipCount ||
        decoded.format == DXGI_FORMAT_UNKNOWN) {
        return false;
    }

    std::vector<D3D11_SUBRESOURCE_DATA> initData(decoded.mipCount);
    for (uint32_t m = 0u; m < decoded.mipCount; ++m) {
        const auto& slice = decoded.mips[m];
        if (slice.data.empty() || slice.rowPitch == 0u) {
            return false;
        }
        initData[m].pSysMem = slice.data.data();
        initData[m].SysMemPitch = slice.rowPitch;
        initData[m].SysMemSlicePitch = slice.slicePitch;
    }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = decoded.width;
    desc.Height = decoded.height;
    desc.MipLevels = decoded.mipCount;
    desc.ArraySize = 1u;
    desc.Format = decoded.format;
    desc.SampleDesc.Count = 1u;
    desc.SampleDesc.Quality = 0u;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = 0u;
    desc.MiscFlags = 0u;

    ID3D11Texture2D* tex = nullptr;
    HRESULT hr = device->CreateTexture2D(&desc, initData.data(), &tex);
    if (FAILED(hr) || !tex) {
        BW_LOG_WARN(
            "Dx7AssetManager: CreateTexture2D(%ux%u, mips=%u, fmt=%u) failed (hr=0x%08X)",
            static_cast<unsigned>(decoded.width),
            static_cast<unsigned>(decoded.height),
            static_cast<unsigned>(decoded.mipCount),
            static_cast<unsigned>(decoded.format),
            static_cast<unsigned>(hr)
        );
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = decoded.format;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MostDetailedMip = 0u;
    srvDesc.Texture2D.MipLevels = decoded.mipCount;

    ID3D11ShaderResourceView* srv = nullptr;
    hr = device->CreateShaderResourceView(tex, &srvDesc, &srv);
    if (FAILED(hr) || !srv) {
        BW_LOG_WARN(
            "Dx7AssetManager: CreateShaderResourceView(fmt=%u) failed (hr=0x%08X)",
            static_cast<unsigned>(decoded.format),
            static_cast<unsigned>(hr)
        );
        SafeRelease(tex);
        return false;
    }

    outTex = tex;
    outSrv = srv;
    return true;
}

uint32_t FloatToBits(float v) noexcept {
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

} // namespace

// ---------------------------------------------------------------------------
// Path Resolution
// ---------------------------------------------------------------------------

std::wstring ResolveAssetPath(const std::wstring& baseDir, std::string_view logicalKey) {
    if (baseDir.empty() || logicalKey.empty()) {
        return {};
    }

    std::string normalizedKey;
    if (!NormalizeLogicalKey(logicalKey, normalizedKey)) {
        return {};
    }

    std::wstring relWide;
    if (!Utf8ToWideStrict(normalizedKey, relWide)) {
        return {};
    }
    for (wchar_t& ch : relWide) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }

    std::wstring root = baseDir;
    while (!root.empty() && (root.back() == L'\\' || root.back() == L'/')) {
        if (root.size() == 3u && root[1] == L':') {
            break;
        }
        root.pop_back();
    }
    if (root.empty()) {
        return {};
    }

    std::wstring candidateBase = root;
    if (candidateBase.back() != L'\\') {
        candidateBase.push_back(L'\\');
    }
    candidateBase += L"bw_assets\\";
    candidateBase += relWide;

    const size_t lastSlash = relWide.find_last_of(L'\\');
    const size_t nameStart = (lastSlash == std::wstring::npos) ? 0u : (lastSlash + 1u);
    const size_t dotPos = relWide.find_last_of(L'.');
    const bool hasExplicitExt =
        (dotPos != std::wstring::npos) && (dotPos > nameStart) && (dotPos + 1u < relWide.size());

    if (hasExplicitExt) {
        return IsRegularFile(candidateBase) ? candidateBase : std::wstring{};
    }

    static constexpr const wchar_t* kProbeExtensions[] = {
        L".dds",
        L".png",
        L".tga",
        L".jpg",
        L".bmp",
    };

    for (const wchar_t* ext : kProbeExtensions) {
        std::wstring probe = candidateBase + ext;
        if (IsRegularFile(probe)) {
            return probe;
        }
    }

    return {};
}

// ---------------------------------------------------------------------------
// Pure CPU DDS Decoder
// ---------------------------------------------------------------------------

bool DecodeDdsFromMemory(
    const uint8_t* bytes,
    size_t size,
    const TextureLoadOptions& opts,
    DecodedTexture2D& outTex
) {
    outTex = {};
    if (!bytes || size < 4u + sizeof(DdsHeader)) {
        return false;
    }

    uint32_t magic = 0u;
    std::memcpy(&magic, bytes, sizeof(magic));
    if (magic != kDdsMagic) {
        return false;
    }

    DdsHeader hdr{};
    std::memcpy(&hdr, bytes + 4u, sizeof(hdr));
    if (hdr.dwSize != sizeof(DdsHeader) || hdr.ddspf.dwSize != sizeof(DdsPixelFormat)) {
        return false;
    }

    if (hdr.dwWidth == 0u || hdr.dwHeight == 0u ||
        hdr.dwWidth > kMaxAssetTextureDimension || hdr.dwHeight > kMaxAssetTextureDimension) {
        return false;
    }

    if ((hdr.dwCaps2 & (kDdsCaps2Cubemap | kDdsCaps2Volume)) != 0u) {
        return false;
    }

    if ((hdr.dwFlags & kDdsdMipMapCount) != 0u && hdr.dwMipMapCount == 0u) {
        return false;
    }

    const uint32_t mipCount = (hdr.dwMipMapCount == 0u) ? 1u : hdr.dwMipMapCount;
    const uint32_t maxMips = ComputeMaxMipCount(hdr.dwWidth, hdr.dwHeight);
    if (mipCount == 0u || mipCount > maxMips) {
        return false;
    }

    size_t dataOffset = 4u + sizeof(DdsHeader);
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool fillOpaqueAlpha = false;

    const bool hasFourCc = (hdr.ddspf.dwFlags & kDdpfFourCc) != 0u;
    if (hasFourCc && hdr.ddspf.dwFourCC == kFourCcDx10) {
        if (size < dataOffset + sizeof(DdsHeaderDxt10)) {
            return false;
        }
        DdsHeaderDxt10 dx10{};
        std::memcpy(&dx10, bytes + dataOffset, sizeof(dx10));
        dataOffset += sizeof(DdsHeaderDxt10);

        if (dx10.resourceDimension != kDx10ResourceDimTexture2D ||
            (dx10.miscFlag & kDx10MiscTextureCube) != 0u ||
            dx10.arraySize != 1u) {
            return false;
        }

        switch (static_cast<DXGI_FORMAT>(dx10.dxgiFormat)) {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                format = opts.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
                break;
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                format = opts.srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
                break;
            case DXGI_FORMAT_BC1_UNORM:
            case DXGI_FORMAT_BC1_UNORM_SRGB:
                format = opts.srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
                break;
            case DXGI_FORMAT_BC2_UNORM:
            case DXGI_FORMAT_BC2_UNORM_SRGB:
                format = opts.srgb ? DXGI_FORMAT_BC2_UNORM_SRGB : DXGI_FORMAT_BC2_UNORM;
                break;
            case DXGI_FORMAT_BC3_UNORM:
            case DXGI_FORMAT_BC3_UNORM_SRGB:
                format = opts.srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
                break;
            case DXGI_FORMAT_BC5_UNORM:
                // Tangent-space normal maps are strictly linear regardless of opts.srgb.
                format = DXGI_FORMAT_BC5_UNORM;
                break;
            case DXGI_FORMAT_BC7_UNORM:
            case DXGI_FORMAT_BC7_UNORM_SRGB:
                format = opts.srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
                break;
            default:
                return false;
        }
    } else if (hasFourCc) {
        switch (hdr.ddspf.dwFourCC) {
            case kFourCcDxt1:
                format = opts.srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
                break;
            case kFourCcDxt3:
                format = opts.srgb ? DXGI_FORMAT_BC2_UNORM_SRGB : DXGI_FORMAT_BC2_UNORM;
                break;
            case kFourCcDxt5:
                format = opts.srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
                break;
            case kFourCcAti2:
            case kFourCcBc5u:
                format = DXGI_FORMAT_BC5_UNORM;
                break;
            default:
                return false;
        }
    } else if ((hdr.ddspf.dwFlags & kDdpfRgb) != 0u && hdr.ddspf.dwRGBBitCount == 32u) {
        const bool hasAlphaMask = (hdr.ddspf.dwFlags & kDdpfAlphaPixels) != 0u &&
                                  hdr.ddspf.dwABitMask == 0xFF000000u;
        const bool isRgba = hdr.ddspf.dwRBitMask == 0x000000FFu &&
                            hdr.ddspf.dwGBitMask == 0x0000FF00u &&
                            hdr.ddspf.dwBBitMask == 0x00FF0000u;
        const bool isBgra = hdr.ddspf.dwRBitMask == 0x00FF0000u &&
                            hdr.ddspf.dwGBitMask == 0x0000FF00u &&
                            hdr.ddspf.dwBBitMask == 0x000000FFu;
        if (!hasAlphaMask && hdr.ddspf.dwABitMask != 0u) {
            return false;
        }
        if (isRgba) {
            format = opts.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
            fillOpaqueAlpha = !hasAlphaMask;
        } else if (isBgra) {
            format = opts.srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
            fillOpaqueAlpha = !hasAlphaMask;
        } else {
            return false;
        }
    } else {
        return false;
    }

    const bool isBc = IsBlockCompressedFormat(format);
    const uint32_t blockBytes = BlockBytesForFormat(format);

    DecodedTexture2D decoded{};
    decoded.width = hdr.dwWidth;
    decoded.height = hdr.dwHeight;
    decoded.mipCount = mipCount;
    decoded.format = format;
    decoded.mips.reserve(mipCount);

    size_t offset = dataOffset;
    for (uint32_t m = 0u; m < mipCount; ++m) {
        const uint32_t mw = std::max(1u, hdr.dwWidth >> m);
        const uint32_t mh = std::max(1u, hdr.dwHeight >> m);

        uint64_t rowPitch64 = 0u;
        uint64_t slicePitch64 = 0u;
        if (isBc) {
            const uint64_t blocksX = std::max<uint64_t>(1u, (static_cast<uint64_t>(mw) + 3u) / 4u);
            const uint64_t blocksY = std::max<uint64_t>(1u, (static_cast<uint64_t>(mh) + 3u) / 4u);
            rowPitch64 = blocksX * static_cast<uint64_t>(blockBytes);
            slicePitch64 = rowPitch64 * blocksY;
        } else {
            rowPitch64 = static_cast<uint64_t>(mw) * 4u;
            slicePitch64 = rowPitch64 * static_cast<uint64_t>(mh);
        }

        if (rowPitch64 == 0u || slicePitch64 == 0u ||
            rowPitch64 > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) ||
            slicePitch64 > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) ||
            slicePitch64 > static_cast<uint64_t>(size - offset)) {
            return false;
        }

        DecodedTexture2D::MipSlice slice{};
        slice.width = mw;
        slice.height = mh;
        slice.rowPitch = static_cast<uint32_t>(rowPitch64);
        slice.slicePitch = static_cast<uint32_t>(slicePitch64);
        slice.data.resize(slice.slicePitch);
        std::memcpy(slice.data.data(), bytes + offset, slice.slicePitch);

        if (fillOpaqueAlpha) {
            const size_t pxCount = static_cast<size_t>(mw) * static_cast<size_t>(mh);
            for (size_t i = 0u; i < pxCount; ++i) {
                slice.data[i * 4u + 3u] = 255u;
            }
        }

        offset += slice.slicePitch;
        decoded.mips.push_back(std::move(slice));
    }

    if (!isBc && decoded.mipCount == 1u && opts.generateMips) {
        BuildMipChainAndCoverage(decoded, opts);
    }

    outTex = std::move(decoded);
    return true;
}

// ---------------------------------------------------------------------------
// Pure CPU General Image Decoder (DDS + PNG/TGA/JPG/BMP via stb_image)
// ---------------------------------------------------------------------------

bool DecodeImageFromMemory(
    const uint8_t* bytes,
    size_t size,
    const TextureLoadOptions& opts,
    DecodedTexture2D& outTex
) {
    outTex = {};
    if (!bytes || size < 4u) {
        return false;
    }

    if (bytes[0] == 'D' && bytes[1] == 'D' && bytes[2] == 'S' && bytes[3] == ' ') {
        return DecodeDdsFromMemory(bytes, size, opts, outTex);
    }

    if (size > static_cast<size_t>(INT_MAX)) {
        return false;
    }

    int infoW = 0;
    int infoH = 0;
    int infoComp = 0;
    if (!stbi_info_from_memory(bytes, static_cast<int>(size), &infoW, &infoH, &infoComp)) {
        return false;
    }
    if (infoW <= 0 || infoH <= 0 ||
        static_cast<uint32_t>(infoW) > kMaxAssetTextureDimension ||
        static_cast<uint32_t>(infoH) > kMaxAssetTextureDimension) {
        return false;
    }

    int w = 0;
    int h = 0;
    int comp = 0;
    stbi_uc* pixels = stbi_load_from_memory(bytes, static_cast<int>(size), &w, &h, &comp, 4);
    if (!pixels) {
        return false;
    }

    if (w <= 0 || h <= 0 ||
        static_cast<uint32_t>(w) > kMaxAssetTextureDimension ||
        static_cast<uint32_t>(h) > kMaxAssetTextureDimension) {
        stbi_image_free(pixels);
        return false;
    }

    const uint32_t width = static_cast<uint32_t>(w);
    const uint32_t height = static_cast<uint32_t>(h);
    const uint64_t rowPitch64 = static_cast<uint64_t>(width) * 4u;
    const uint64_t slicePitch64 = rowPitch64 * static_cast<uint64_t>(height);
    if (slicePitch64 > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
        stbi_image_free(pixels);
        return false;
    }

    DecodedTexture2D decoded{};
    decoded.width = width;
    decoded.height = height;
    decoded.mipCount = 1u;
    decoded.format = opts.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;

    DecodedTexture2D::MipSlice mip0{};
    mip0.width = width;
    mip0.height = height;
    mip0.rowPitch = static_cast<uint32_t>(rowPitch64);
    mip0.slicePitch = static_cast<uint32_t>(slicePitch64);
    mip0.data.resize(mip0.slicePitch);
    std::memcpy(mip0.data.data(), pixels, mip0.slicePitch);
    stbi_image_free(pixels);

    decoded.mips.push_back(std::move(mip0));

    if (opts.generateMips) {
        BuildMipChainAndCoverage(decoded, opts);
    }

    outTex = std::move(decoded);
    return true;
}

// ---------------------------------------------------------------------------
// Dx7AssetManager
// ---------------------------------------------------------------------------

bool Dx7AssetManager::CacheKey::operator<(const CacheKey& rhs) const noexcept {
    if (baseDir != rhs.baseDir) return baseDir < rhs.baseDir;
    if (logicalKey != rhs.logicalKey) return logicalKey < rhs.logicalKey;
    if (srgb != rhs.srgb) return srgb < rhs.srgb;
    if (generateMips != rhs.generateMips) return generateMips < rhs.generateMips;
    if (preserveAlphaCoverage != rhs.preserveAlphaCoverage) return preserveAlphaCoverage < rhs.preserveAlphaCoverage;
    if (weightMipsByAlpha != rhs.weightMipsByAlpha) return weightMipsByAlpha < rhs.weightMipsByAlpha;
    return alphaCoverageRefBits < rhs.alphaCoverageRefBits;
}

Dx7AssetManager::CacheKey Dx7AssetManager::MakeCacheKey(
    const std::wstring& baseDir,
    const std::string& normalizedKey,
    const TextureLoadOptions& opts
) {
    CacheKey key{};
    key.baseDir = baseDir;
    key.logicalKey = normalizedKey;
    key.srgb = opts.srgb;
    key.generateMips = opts.generateMips;
    key.preserveAlphaCoverage = opts.preserveAlphaCoverage;
    key.weightMipsByAlpha = opts.weightMipsByAlpha;
    const float canonicalRef = opts.preserveAlphaCoverage
        ? std::clamp(opts.alphaCoverageRef, 0.01f, 0.99f)
        : 0.0f;
    key.alphaCoverageRefBits = FloatToBits(canonicalRef);
    return key;
}

bool Dx7AssetManager::LoadOrReloadEntryLocked(
    ID3D11Device* device,
    const CacheKey& key,
    const TextureLoadOptions& opts,
    CachedTextureEntry& entry,
    uint64_t nowTickMs,
    bool isInitialLoad
) {
    entry.lastProbeTickMs = nowTickMs;

    const std::wstring resolvedPath = ResolveAssetPath(key.baseDir, key.logicalKey);
    if (resolvedPath.empty()) {
        if (!entry.missing) {
            SafeRelease(entry.srv);
            SafeRelease(entry.texture);
            entry.resolvedPath.clear();
            entry.lastWriteTime = {};
            entry.fileSize = 0u;
            entry.width = 0u;
            entry.height = 0u;
            entry.mipCount = 0u;
            entry.format = DXGI_FORMAT_UNKNOWN;
            entry.missing = true;
            entry.loadFailed = false;
            BW_LOG_INFO("Dx7AssetManager: asset '%s' removed from disk; unloaded GPU texture", key.logicalKey.c_str());
            return true;
        }
        entry.resolvedPath.clear();
        entry.lastWriteTime = {};
        entry.fileSize = 0u;
        entry.missing = true;
        entry.loadFailed = false;
        return false;
    }

    FILETIME writeTime{};
    uint64_t fileSize = 0u;
    if (!QueryFileMeta(resolvedPath, writeTime, fileSize)) {
        return false;
    }

    const bool sameMeta =
        !isInitialLoad &&
        entry.resolvedPath == resolvedPath &&
        FileTimeEquals(entry.lastWriteTime, writeTime) &&
        entry.fileSize == fileSize;
    if (sameMeta && ((!entry.missing && !entry.loadFailed && entry.srv != nullptr) || entry.loadFailed)) {
        return false;
    }

    ++loadAttemptCount_;

    auto markLoadFailed = [&]() noexcept {
        entry.resolvedPath = resolvedPath;
        entry.lastWriteTime = writeTime;
        entry.fileSize = fileSize;
        entry.loadFailed = true;
        if (isInitialLoad || entry.missing || entry.srv == nullptr) {
            entry.missing = true;
        }
    };

    std::vector<uint8_t> fileBytes;
    if (!ReadFileToMemory(resolvedPath, fileBytes)) {
        markLoadFailed();
        BW_LOG_WARN("Dx7AssetManager: failed to read asset '%s'", key.logicalKey.c_str());
        return false;
    }

    DecodedTexture2D decoded{};
    if (!DecodeImageFromMemory(fileBytes.data(), fileBytes.size(), opts, decoded)) {
        markLoadFailed();
        BW_LOG_WARN("Dx7AssetManager: failed to decode asset '%s'", key.logicalKey.c_str());
        return false;
    }

    ID3D11Texture2D* newTex = nullptr;
    ID3D11ShaderResourceView* newSrv = nullptr;
    if (!UploadDecodedTextureToD3D11(device, decoded, newTex, newSrv)) {
        markLoadFailed();
        return false;
    }

    SafeRelease(entry.srv);
    SafeRelease(entry.texture);

    entry.texture = newTex;
    entry.srv = newSrv;
    entry.resolvedPath = resolvedPath;
    entry.lastWriteTime = writeTime;
    entry.fileSize = fileSize;
    entry.width = decoded.width;
    entry.height = decoded.height;
    entry.mipCount = decoded.mipCount;
    entry.format = decoded.format;
    entry.missing = false;
    entry.loadFailed = false;

    BW_LOG_INFO(
        "Dx7AssetManager: %s '%s' (%ux%u, mips=%u, fmt=%u)",
        isInitialLoad ? "loaded" : "hot-reloaded",
        key.logicalKey.c_str(),
        static_cast<unsigned>(entry.width),
        static_cast<unsigned>(entry.height),
        static_cast<unsigned>(entry.mipCount),
        static_cast<unsigned>(entry.format)
    );
    return true;
}

ID3D11ShaderResourceView* Dx7AssetManager::GetOrLoadTexture(
    ID3D11Device* device,
    const std::wstring& baseDir,
    std::string_view logicalKey,
    const TextureLoadOptions& opts
) {
    return GetOrLoadTextureAt(device, baseDir, logicalKey, opts, GetTickCount64());
}

ID3D11ShaderResourceView* Dx7AssetManager::GetOrLoadTextureAt(
    ID3D11Device* device,
    const std::wstring& baseDir,
    std::string_view logicalKey,
    const TextureLoadOptions& opts,
    uint64_t nowTickMs
) {
    if (!device || baseDir.empty() || logicalKey.empty()) {
        return nullptr;
    }

    std::string normalizedKey;
    if (!NormalizeLogicalKey(logicalKey, normalizedKey)) {
        return nullptr;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (ownerDevice_ != nullptr && ownerDevice_ != device) {
        ReleaseAllLocked();
    }
    ownerDevice_ = device;

    const CacheKey key = MakeCacheKey(baseDir, normalizedKey, opts);
    auto it = cache_.find(key);
    if (it == cache_.end()) {
        CachedTextureEntry entry{};
        LoadOrReloadEntryLocked(device, key, opts, entry, nowTickMs, /*isInitialLoad=*/true);
        auto [insertedIt, _] = cache_.emplace(key, std::move(entry));
        return insertedIt->second.srv;
    }

    CachedTextureEntry& entry = it->second;
    if (nowTickMs >= entry.lastProbeTickMs &&
        (nowTickMs - entry.lastProbeTickMs) >= kAssetHotReloadIntervalMs) {
        LoadOrReloadEntryLocked(device, key, opts, entry, nowTickMs, /*isInitialLoad=*/false);
    }

    return entry.srv;
}

bool Dx7AssetManager::MaybeHotReloadTexture(ID3D11Device* device, std::string_view logicalKey) {
    return MaybeHotReloadTextureAt(device, logicalKey, GetTickCount64());
}

bool Dx7AssetManager::MaybeHotReloadTextureAt(
    ID3D11Device* device,
    std::string_view logicalKey,
    uint64_t nowTickMs
) {
    if (!device || logicalKey.empty()) {
        return false;
    }

    std::string normalizedKey;
    if (!NormalizeLogicalKey(logicalKey, normalizedKey)) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (ownerDevice_ != nullptr && ownerDevice_ != device) {
        ReleaseAllLocked();
        return false;
    }

    bool anyReloaded = false;
    for (auto& [key, entry] : cache_) {
        if (key.logicalKey != normalizedKey) {
            continue;
        }
        if (nowTickMs < entry.lastProbeTickMs ||
            (nowTickMs - entry.lastProbeTickMs) < kAssetHotReloadIntervalMs) {
            continue;
        }
        TextureLoadOptions opts{};
        opts.srgb = key.srgb;
        opts.generateMips = key.generateMips;
        opts.preserveAlphaCoverage = key.preserveAlphaCoverage;
        opts.weightMipsByAlpha = key.weightMipsByAlpha;
        if (opts.preserveAlphaCoverage) {
            std::memcpy(&opts.alphaCoverageRef, &key.alphaCoverageRefBits, sizeof(opts.alphaCoverageRef));
        }
        if (LoadOrReloadEntryLocked(device, key, opts, entry, nowTickMs, /*isInitialLoad=*/false)) {
            anyReloaded = true;
        }
    }
    return anyReloaded;
}

void Dx7AssetManager::ReleaseAllLocked() noexcept {
    for (auto& [_, entry] : cache_) {
        SafeRelease(entry.srv);
        SafeRelease(entry.texture);
    }
    cache_.clear();
    ownerDevice_ = nullptr;
}

void Dx7AssetManager::ReleaseAll() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    ReleaseAllLocked();
}

size_t Dx7AssetManager::GetCachedEntryCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return cache_.size();
}

uint64_t Dx7AssetManager::GetLoadAttemptCountForTest() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return loadAttemptCount_;
}

bool Dx7AssetManager::TryGetTextureInfo(
    const std::wstring& baseDir,
    std::string_view logicalKey,
    const TextureLoadOptions& opts,
    uint32_t& outWidth,
    uint32_t& outHeight,
    uint32_t& outMipCount,
    DXGI_FORMAT& outFormat
) const noexcept {
    outWidth = 0u;
    outHeight = 0u;
    outMipCount = 0u;
    outFormat = DXGI_FORMAT_UNKNOWN;

    std::string normalizedKey;
    if (baseDir.empty() || !NormalizeLogicalKey(logicalKey, normalizedKey)) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const CacheKey key = MakeCacheKey(baseDir, normalizedKey, opts);
    const auto it = cache_.find(key);
    if (it == cache_.end() || it->second.missing || it->second.srv == nullptr) {
        return false;
    }
    outWidth = it->second.width;
    outHeight = it->second.height;
    outMipCount = it->second.mipCount;
    outFormat = it->second.format;
    return true;
}

} // namespace bw::dx7
