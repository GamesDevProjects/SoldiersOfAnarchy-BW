#include "dx7/dx7_formats.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bw::dx7 {

namespace {

inline uint8_t Expand1To8(uint32_t v) noexcept {
    return v ? 255u : 0u;
}

inline uint8_t Expand4To8(uint32_t v) noexcept {
    return static_cast<uint8_t>((v << 4) | v);
}

inline uint8_t Expand5To8(uint32_t v) noexcept {
    return static_cast<uint8_t>((v << 3) | (v >> 2));
}

inline uint8_t Expand6To8(uint32_t v) noexcept {
    return static_cast<uint8_t>((v << 2) | (v >> 4));
}

inline uint32_t Quantize8To1(uint8_t v) noexcept {
    return (v >= 128u) ? 1u : 0u;
}

inline uint32_t Quantize8To4(uint8_t v) noexcept {
    return (static_cast<uint32_t>(v) * 15u + 127u) / 255u;
}

inline uint32_t Quantize8To5(uint8_t v) noexcept {
    return (static_cast<uint32_t>(v) * 31u + 127u) / 255u;
}

inline uint32_t Quantize8To6(uint8_t v) noexcept {
    return (static_cast<uint32_t>(v) * 63u + 127u) / 255u;
}

inline bool IsZ24HighShifted(const DDPIXELFORMAT& pf) noexcept {
    return pf.dwZBitMask == 0xFFFFFF00u;
}

inline bool IsGenericRgbFormat(PixelFormat fmt) noexcept {
    return fmt == PixelFormat::GenericRgb16 ||
           fmt == PixelFormat::GenericRgb24 ||
           fmt == PixelFormat::GenericRgb32;
}

struct MaskInfo {
    uint32_t mask = 0u;
    uint32_t shift = 0u;
    uint32_t bits = 0u;
    uint32_t maxVal = 0u;
};

inline bool IsContiguousMask(uint32_t mask, uint32_t validBits) noexcept {
    if (mask == 0u || (mask & ~validBits) != 0u) {
        return false;
    }
    uint32_t m = mask;
    while ((m & 1u) == 0u) {
        m >>= 1u;
    }
    const uint64_t m64 = static_cast<uint64_t>(m);
    return (m64 & (m64 + 1ull)) == 0ull;
}

inline bool AreValidGenericRgbMasks(const DDPIXELFORMAT& pf, uint32_t validBits) noexcept {
    const uint32_t r = pf.dwRBitMask;
    const uint32_t g = pf.dwGBitMask;
    const uint32_t b = pf.dwBBitMask;
    if (!IsContiguousMask(r, validBits) ||
        !IsContiguousMask(g, validBits) ||
        !IsContiguousMask(b, validBits)) {
        return false;
    }
    if ((r & g) != 0u || (r & b) != 0u || (g & b) != 0u) {
        return false;
    }
    const bool hasAlpha = (pf.dwFlags & kDDPF_ALPHAPIXELS) != 0u;
    if (hasAlpha && pf.dwRGBAlphaBitMask != 0u) {
        const uint32_t a = pf.dwRGBAlphaBitMask;
        if (!IsContiguousMask(a, validBits) || (a & (r | g | b)) != 0u) {
            return false;
        }
    }
    return true;
}

inline MaskInfo AnalyzeMask(uint32_t mask) noexcept {
    MaskInfo info{};
    if (mask == 0u) {
        return info;
    }
    info.mask = mask;
    uint32_t m = mask;
    while ((m & 1u) == 0u) {
        ++info.shift;
        m >>= 1u;
    }
    while ((m & 1u) != 0u) {
        ++info.bits;
        m >>= 1u;
    }
    info.maxVal = (info.bits >= 32u) ? 0xFFFFFFFFu : ((1u << info.bits) - 1u);
    return info;
}

inline uint8_t ExtractChannel8(uint32_t rawPixel, const MaskInfo& info) noexcept {
    if (info.bits == 0u || info.maxVal == 0u) {
        return 0u;
    }
    const uint32_t v = (rawPixel & info.mask) >> info.shift;
    if (info.bits == 8u) {
        return static_cast<uint8_t>(v);
    }
    return static_cast<uint8_t>(
        (static_cast<uint64_t>(v) * 255ull + (static_cast<uint64_t>(info.maxVal) / 2ull)) /
        static_cast<uint64_t>(info.maxVal)
    );
}

inline uint32_t PackChannel8(uint8_t value, const MaskInfo& info) noexcept {
    if (info.bits == 0u || info.maxVal == 0u) {
        return 0u;
    }
    if (info.bits == 8u) {
        return static_cast<uint32_t>(value) << info.shift;
    }
    const uint64_t quantized =
        (static_cast<uint64_t>(value) * static_cast<uint64_t>(info.maxVal) + 127ull) / 255ull;
    return (static_cast<uint32_t>(quantized) << info.shift) & info.mask;
}

inline bool AreFormatsIdentical(
    PixelFormat dstFmt,
    const DDPIXELFORMAT& dstPf,
    PixelFormat srcFmt,
    const DDPIXELFORMAT& srcPf
) noexcept {
    if (dstFmt != srcFmt) {
        return false;
    }
    if (IsDepthFormat(dstFmt)) {
        return dstPf.dwZBitMask == srcPf.dwZBitMask;
    }
    if (IsGenericRgbFormat(dstFmt)) {
        const uint32_t dstAlphaMask = ((dstPf.dwFlags & kDDPF_ALPHAPIXELS) != 0u) ? dstPf.dwRGBAlphaBitMask : 0u;
        const uint32_t srcAlphaMask = ((srcPf.dwFlags & kDDPF_ALPHAPIXELS) != 0u) ? srcPf.dwRGBAlphaBitMask : 0u;
        return dstPf.dwRGBBitCount == srcPf.dwRGBBitCount &&
               dstPf.dwRBitMask == srcPf.dwRBitMask &&
               dstPf.dwGBitMask == srcPf.dwGBitMask &&
               dstPf.dwBBitMask == srcPf.dwBBitMask &&
               dstAlphaMask == srcAlphaMask;
    }
    return true;
}

bool ValidateRect(const RECT& rc, uint32_t width, uint32_t height) noexcept {
    return rc.left >= 0 && rc.top >= 0 &&
           rc.left < rc.right && rc.top < rc.bottom &&
           static_cast<uint32_t>(rc.right) <= width &&
           static_cast<uint32_t>(rc.bottom) <= height;
}

inline uint8_t BilinearChannel(uint8_t c00, uint8_t c10, uint8_t c01, uint8_t c11, uint32_t fx, uint32_t fy) noexcept {
    // fx, fy in [0, 256]
    const uint32_t wx0 = 256u - fx;
    const uint32_t wx1 = fx;
    const uint32_t wy0 = 256u - fy;
    const uint32_t wy1 = fy;
    const uint32_t top = static_cast<uint32_t>(c00) * wx0 + static_cast<uint32_t>(c10) * wx1;
    const uint32_t bot = static_cast<uint32_t>(c01) * wx0 + static_cast<uint32_t>(c11) * wx1;
    const uint32_t val = (top * wy0 + bot * wy1 + 32768u) >> 16;
    return static_cast<uint8_t>(std::min<uint32_t>(val, 255u));
}

} // namespace

PixelFormat IdentifyPixelFormat(const DDPIXELFORMAT& pf) noexcept {
    if ((pf.dwFlags & kDDPF_ZBUFFER) != 0) {
        if (pf.dwZBufferBitDepth == 16u) {
            return PixelFormat::Z16;
        }
        if (pf.dwZBufferBitDepth == 24u) {
            return PixelFormat::Z24;
        }
        if (pf.dwZBufferBitDepth == 32u) {
            if (pf.dwZBitMask == 0x00FFFFFFu || pf.dwZBitMask == 0xFFFFFF00u) {
                return PixelFormat::Z24X8;
            }
            return PixelFormat::Z32;
        }
        return PixelFormat::Unknown;
    }

    if ((pf.dwFlags & kDDPF_RGB) == 0 || (pf.dwFlags & (kDDPF_FOURCC | kDDPF_PALETTEINDEXED8)) != 0) {
        return PixelFormat::Unknown;
    }

    const bool hasAlphaFlag = (pf.dwFlags & kDDPF_ALPHAPIXELS) != 0;

    if (pf.dwRGBBitCount == 16u) {
        if (pf.dwRBitMask == 0x0000F800u && pf.dwGBitMask == 0x000007E0u && pf.dwBBitMask == 0x0000001Fu &&
            (!hasAlphaFlag || pf.dwRGBAlphaBitMask == 0u)) {
            return PixelFormat::R5G6B5;
        }
        if (pf.dwRBitMask == 0x00007C00u && pf.dwGBitMask == 0x000003E0u && pf.dwBBitMask == 0x0000001Fu) {
            if (hasAlphaFlag && pf.dwRGBAlphaBitMask == 0x00008000u) {
                return PixelFormat::A1R5G5B5;
            }
            if (!hasAlphaFlag || pf.dwRGBAlphaBitMask == 0u) {
                return PixelFormat::X1R5G5B5;
            }
        }
        if (pf.dwRBitMask == 0x00000F00u && pf.dwGBitMask == 0x000000F0u && pf.dwBBitMask == 0x0000000Fu &&
            hasAlphaFlag && pf.dwRGBAlphaBitMask == 0x0000F000u) {
            return PixelFormat::A4R4G4B4;
        }
        if (AreValidGenericRgbMasks(pf, 0x0000FFFFu)) {
            return PixelFormat::GenericRgb16;
        }
        return PixelFormat::Unknown;
    }

    if (pf.dwRGBBitCount == 24u) {
        if (!hasAlphaFlag || pf.dwRGBAlphaBitMask == 0u) {
            if (pf.dwRBitMask == 0x00FF0000u && pf.dwGBitMask == 0x0000FF00u && pf.dwBBitMask == 0x000000FFu) {
                return PixelFormat::R8G8B8;
            }
            if (pf.dwRBitMask == 0x000000FFu && pf.dwGBitMask == 0x0000FF00u && pf.dwBBitMask == 0x00FF0000u) {
                return PixelFormat::B8G8R8;
            }
        }
        if (AreValidGenericRgbMasks(pf, 0x00FFFFFFu)) {
            return PixelFormat::GenericRgb24;
        }
        return PixelFormat::Unknown;
    }

    if (pf.dwRGBBitCount == 32u) {
        if (pf.dwRBitMask == 0x00FF0000u && pf.dwGBitMask == 0x0000FF00u && pf.dwBBitMask == 0x000000FFu) {
            if (hasAlphaFlag && pf.dwRGBAlphaBitMask == 0xFF000000u) {
                return PixelFormat::A8R8G8B8;
            }
            if (!hasAlphaFlag || pf.dwRGBAlphaBitMask == 0u) {
                return PixelFormat::X8R8G8B8;
            }
        }
        if (AreValidGenericRgbMasks(pf, 0xFFFFFFFFu)) {
            return PixelFormat::GenericRgb32;
        }
        return PixelFormat::Unknown;
    }

    return PixelFormat::Unknown;
}

DDPIXELFORMAT MakePixelFormat(PixelFormat fmt) noexcept {
    DDPIXELFORMAT pf{};
    pf.dwSize = sizeof(DDPIXELFORMAT);

    switch (fmt) {
        case PixelFormat::R5G6B5:
            pf.dwFlags = kDDPF_RGB;
            pf.dwRGBBitCount = 16u;
            pf.dwRBitMask = 0x0000F800u;
            pf.dwGBitMask = 0x000007E0u;
            pf.dwBBitMask = 0x0000001Fu;
            pf.dwRGBAlphaBitMask = 0x00000000u;
            break;
        case PixelFormat::X1R5G5B5:
            pf.dwFlags = kDDPF_RGB;
            pf.dwRGBBitCount = 16u;
            pf.dwRBitMask = 0x00007C00u;
            pf.dwGBitMask = 0x000003E0u;
            pf.dwBBitMask = 0x0000001Fu;
            pf.dwRGBAlphaBitMask = 0x00000000u;
            break;
        case PixelFormat::A1R5G5B5:
            pf.dwFlags = kDDPF_RGB | kDDPF_ALPHAPIXELS;
            pf.dwRGBBitCount = 16u;
            pf.dwRBitMask = 0x00007C00u;
            pf.dwGBitMask = 0x000003E0u;
            pf.dwBBitMask = 0x0000001Fu;
            pf.dwRGBAlphaBitMask = 0x00008000u;
            break;
        case PixelFormat::A4R4G4B4:
            pf.dwFlags = kDDPF_RGB | kDDPF_ALPHAPIXELS;
            pf.dwRGBBitCount = 16u;
            pf.dwRBitMask = 0x00000F00u;
            pf.dwGBitMask = 0x000000F0u;
            pf.dwBBitMask = 0x0000000Fu;
            pf.dwRGBAlphaBitMask = 0x0000F000u;
            break;
        case PixelFormat::R8G8B8:
            pf.dwFlags = kDDPF_RGB;
            pf.dwRGBBitCount = 24u;
            pf.dwRBitMask = 0x00FF0000u;
            pf.dwGBitMask = 0x0000FF00u;
            pf.dwBBitMask = 0x000000FFu;
            pf.dwRGBAlphaBitMask = 0x00000000u;
            break;
        case PixelFormat::B8G8R8:
            pf.dwFlags = kDDPF_RGB;
            pf.dwRGBBitCount = 24u;
            pf.dwRBitMask = 0x000000FFu;
            pf.dwGBitMask = 0x0000FF00u;
            pf.dwBBitMask = 0x00FF0000u;
            pf.dwRGBAlphaBitMask = 0x00000000u;
            break;
        case PixelFormat::X8R8G8B8:
            pf.dwFlags = kDDPF_RGB;
            pf.dwRGBBitCount = 32u;
            pf.dwRBitMask = 0x00FF0000u;
            pf.dwGBitMask = 0x0000FF00u;
            pf.dwBBitMask = 0x000000FFu;
            pf.dwRGBAlphaBitMask = 0x00000000u;
            break;
        case PixelFormat::A8R8G8B8:
            pf.dwFlags = kDDPF_RGB | kDDPF_ALPHAPIXELS;
            pf.dwRGBBitCount = 32u;
            pf.dwRBitMask = 0x00FF0000u;
            pf.dwGBitMask = 0x0000FF00u;
            pf.dwBBitMask = 0x000000FFu;
            pf.dwRGBAlphaBitMask = 0xFF000000u;
            break;
        case PixelFormat::GenericRgb16:
            pf.dwFlags = kDDPF_RGB;
            pf.dwRGBBitCount = 16u;
            break;
        case PixelFormat::GenericRgb24:
            pf.dwFlags = kDDPF_RGB;
            pf.dwRGBBitCount = 24u;
            break;
        case PixelFormat::GenericRgb32:
            pf.dwFlags = kDDPF_RGB;
            pf.dwRGBBitCount = 32u;
            break;
        case PixelFormat::Z16:
            pf.dwFlags = kDDPF_ZBUFFER;
            pf.dwZBufferBitDepth = 16u;
            pf.dwZBitMask = 0x0000FFFFu;
            break;
        case PixelFormat::Z24:
            pf.dwFlags = kDDPF_ZBUFFER;
            pf.dwZBufferBitDepth = 24u;
            pf.dwZBitMask = 0x00FFFFFFu;
            break;
        case PixelFormat::Z24X8:
            pf.dwFlags = kDDPF_ZBUFFER;
            pf.dwZBufferBitDepth = 32u;
            pf.dwZBitMask = 0x00FFFFFFu;
            break;
        case PixelFormat::Z32:
            pf.dwFlags = kDDPF_ZBUFFER;
            pf.dwZBufferBitDepth = 32u;
            pf.dwZBitMask = 0xFFFFFFFFu;
            break;
        case PixelFormat::Unknown:
        default:
            break;
    }
    return pf;
}

uint32_t PixelFormatBytesPerPixel(PixelFormat fmt) noexcept {
    switch (fmt) {
        case PixelFormat::R5G6B5:
        case PixelFormat::X1R5G5B5:
        case PixelFormat::A1R5G5B5:
        case PixelFormat::A4R4G4B4:
        case PixelFormat::GenericRgb16:
        case PixelFormat::Z16:
            return 2u;
        case PixelFormat::R8G8B8:
        case PixelFormat::B8G8R8:
        case PixelFormat::GenericRgb24:
        case PixelFormat::Z24:
            return 3u;
        case PixelFormat::X8R8G8B8:
        case PixelFormat::A8R8G8B8:
        case PixelFormat::GenericRgb32:
        case PixelFormat::Z24X8:
        case PixelFormat::Z32:
            return 4u;
        case PixelFormat::Unknown:
        default:
            return 0u;
    }
}

uint32_t PixelFormatBitCount(PixelFormat fmt) noexcept {
    return PixelFormatBytesPerPixel(fmt) * 8u;
}

uint32_t ComputeAlignedPitch(uint32_t width, PixelFormat fmt) noexcept {
    const uint32_t bppBytes = PixelFormatBytesPerPixel(fmt);
    if (bppBytes == 0u || width == 0u) return 0u;
    const uint64_t rawBytes = static_cast<uint64_t>(width) * bppBytes;
    const uint64_t aligned = (rawBytes + 3u) & ~uint64_t{3u};
    return static_cast<uint32_t>(aligned);
}

bool IsDepthFormat(PixelFormat fmt) noexcept {
    return fmt == PixelFormat::Z16 || fmt == PixelFormat::Z24 ||
           fmt == PixelFormat::Z24X8 || fmt == PixelFormat::Z32;
}

bool HasAlphaChannel(PixelFormat fmt) noexcept {
    return fmt == PixelFormat::A1R5G5B5 || fmt == PixelFormat::A4R4G4B4 ||
           fmt == PixelFormat::A8R8G8B8;
}

bool HasAlphaChannel(PixelFormat fmt, const DDPIXELFORMAT& pf) noexcept {
    if (IsGenericRgbFormat(fmt)) {
        return (pf.dwFlags & kDDPF_ALPHAPIXELS) != 0u && pf.dwRGBAlphaBitMask != 0u;
    }
    return HasAlphaChannel(fmt);
}

DXGI_FORMAT PixelFormatToDxgi(PixelFormat fmt) noexcept {
    switch (fmt) {
        case PixelFormat::R5G6B5:
        case PixelFormat::X1R5G5B5:
        case PixelFormat::A1R5G5B5:
        case PixelFormat::A4R4G4B4:
        case PixelFormat::R8G8B8:
        case PixelFormat::B8G8R8:
        case PixelFormat::X8R8G8B8:
        case PixelFormat::A8R8G8B8:
        case PixelFormat::GenericRgb16:
        case PixelFormat::GenericRgb24:
        case PixelFormat::GenericRgb32:
            // All color formats upload via ConvertToRgba8 into DXGI_FORMAT_R8G8B8A8_UNORM
            // (matching D3D11Backend::SyncSurfaceTexture).
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case PixelFormat::Z16:
            return DXGI_FORMAT_D16_UNORM;
        case PixelFormat::Z24:
        case PixelFormat::Z24X8:
            return DXGI_FORMAT_D24_UNORM_S8_UINT;
        case PixelFormat::Z32:
            return DXGI_FORMAT_D32_FLOAT;
        case PixelFormat::Unknown:
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

uint32_t PixelFormatColorKeyMask(PixelFormat fmt, const DDPIXELFORMAT& pf) noexcept {
    switch (fmt) {
        case PixelFormat::R5G6B5:
            return 0x0000FFFFu;
        case PixelFormat::X1R5G5B5:
        case PixelFormat::A1R5G5B5:
            return 0x00007FFFu;
        case PixelFormat::A4R4G4B4:
            return 0x00000FFFu;
        case PixelFormat::R8G8B8:
        case PixelFormat::B8G8R8:
        case PixelFormat::X8R8G8B8:
        case PixelFormat::A8R8G8B8:
            return 0x00FFFFFFu;
        case PixelFormat::GenericRgb16:
            return (pf.dwRBitMask | pf.dwGBitMask | pf.dwBBitMask) & 0x0000FFFFu;
        case PixelFormat::GenericRgb24:
            return (pf.dwRBitMask | pf.dwGBitMask | pf.dwBBitMask) & 0x00FFFFFFu;
        case PixelFormat::GenericRgb32:
            return pf.dwRBitMask | pf.dwGBitMask | pf.dwBBitMask;
        case PixelFormat::Z16:
            return 0x0000FFFFu;
        case PixelFormat::Z24:
            return 0x00FFFFFFu;
        case PixelFormat::Z24X8:
            return pf.dwZBitMask ? pf.dwZBitMask : 0x00FFFFFFu;
        case PixelFormat::Z32:
            return 0xFFFFFFFFu;
        case PixelFormat::Unknown:
        default:
            return pf.dwRBitMask | pf.dwGBitMask | pf.dwBBitMask;
    }
}

uint32_t ReadRawPixel(const uint8_t* row, uint32_t x, PixelFormat fmt) noexcept {
    switch (fmt) {
        case PixelFormat::R5G6B5:
        case PixelFormat::X1R5G5B5:
        case PixelFormat::A1R5G5B5:
        case PixelFormat::A4R4G4B4:
        case PixelFormat::GenericRgb16:
        case PixelFormat::Z16: {
            uint16_t v = 0;
            std::memcpy(&v, row + static_cast<size_t>(x) * 2u, sizeof(v));
            return v;
        }
        case PixelFormat::R8G8B8:
        case PixelFormat::B8G8R8:
        case PixelFormat::GenericRgb24:
        case PixelFormat::Z24: {
            // Exact 3-byte little-endian load (never reads a 4th byte past end of row/buffer).
            const uint8_t* p = row + static_cast<size_t>(x) * 3u;
            return static_cast<uint32_t>(p[0]) |
                   (static_cast<uint32_t>(p[1]) << 8) |
                   (static_cast<uint32_t>(p[2]) << 16);
        }
        case PixelFormat::X8R8G8B8:
        case PixelFormat::A8R8G8B8:
        case PixelFormat::GenericRgb32:
        case PixelFormat::Z24X8:
        case PixelFormat::Z32: {
            uint32_t v = 0;
            std::memcpy(&v, row + static_cast<size_t>(x) * 4u, sizeof(v));
            return v;
        }
        case PixelFormat::Unknown:
        default:
            return 0u;
    }
}

void WriteRawPixel(uint8_t* row, uint32_t x, PixelFormat fmt, uint32_t raw) noexcept {
    switch (fmt) {
        case PixelFormat::R5G6B5:
        case PixelFormat::X1R5G5B5:
        case PixelFormat::A1R5G5B5:
        case PixelFormat::A4R4G4B4:
        case PixelFormat::GenericRgb16:
        case PixelFormat::Z16: {
            const uint16_t v = static_cast<uint16_t>(raw & 0xFFFFu);
            std::memcpy(row + static_cast<size_t>(x) * 2u, &v, sizeof(v));
            break;
        }
        case PixelFormat::R8G8B8:
        case PixelFormat::B8G8R8:
        case PixelFormat::GenericRgb24:
        case PixelFormat::Z24: {
            // Exact 3-byte little-endian store (never writes a 4th byte past end of row/buffer).
            uint8_t* p = row + static_cast<size_t>(x) * 3u;
            p[0] = static_cast<uint8_t>(raw & 0xFFu);
            p[1] = static_cast<uint8_t>((raw >> 8) & 0xFFu);
            p[2] = static_cast<uint8_t>((raw >> 16) & 0xFFu);
            break;
        }
        case PixelFormat::X8R8G8B8:
        case PixelFormat::A8R8G8B8:
        case PixelFormat::GenericRgb32:
        case PixelFormat::Z24X8:
        case PixelFormat::Z32: {
            std::memcpy(row + static_cast<size_t>(x) * 4u, &raw, sizeof(raw));
            break;
        }
        case PixelFormat::Unknown:
        default:
            break;
    }
}

bool MatchesColorKey(uint32_t rawPixel, PixelFormat fmt, const DDPIXELFORMAT& pf, const DDCOLORKEY& key) noexcept {
    const uint32_t mask = PixelFormatColorKeyMask(fmt, pf);
    const uint32_t px = rawPixel & mask;
    const uint32_t low = key.dwColorSpaceLowValue & mask;
    const uint32_t high = key.dwColorSpaceHighValue & mask;

    if (low == high) {
        return px == low;
    }

    if (IsDepthFormat(fmt)) {
        const uint32_t lo = std::min(low, high);
        const uint32_t hi = std::max(low, high);
        return px >= lo && px <= hi;
    }

    // Per-channel inclusive color-space comparison for RGB formats.
    const DDPIXELFORMAT effectivePf = (pf.dwRBitMask | pf.dwGBitMask | pf.dwBBitMask) ? pf : MakePixelFormat(fmt);
    const uint32_t rMask = effectivePf.dwRBitMask;
    const uint32_t gMask = effectivePf.dwGBitMask;
    const uint32_t bMask = effectivePf.dwBBitMask;

    const uint32_t pr = px & rMask;
    const uint32_t pg = px & gMask;
    const uint32_t pb = px & bMask;

    const uint32_t lr = low & rMask;
    const uint32_t lg = low & gMask;
    const uint32_t lb = low & bMask;

    const uint32_t hr = high & rMask;
    const uint32_t hg = high & gMask;
    const uint32_t hb = high & bMask;

    return pr >= std::min(lr, hr) && pr <= std::max(lr, hr) &&
           pg >= std::min(lg, hg) && pg <= std::max(lg, hg) &&
           pb >= std::min(lb, hb) && pb <= std::max(lb, hb);
}

uint32_t RawDepthToNormalized32(uint32_t rawDepth, PixelFormat fmt, const DDPIXELFORMAT& pf) noexcept {
    switch (fmt) {
        case PixelFormat::Z16: {
            const uint32_t z16 = rawDepth & 0xFFFFu;
            return (z16 << 16) | z16;
        }
        case PixelFormat::Z24: {
            const uint32_t z24 = rawDepth & 0x00FFFFFFu;
            return (z24 << 8) | (z24 >> 16);
        }
        case PixelFormat::Z24X8: {
            const uint32_t z24 = IsZ24HighShifted(pf) ? ((rawDepth >> 8) & 0x00FFFFFFu) : (rawDepth & 0x00FFFFFFu);
            return (z24 << 8) | (z24 >> 16);
        }
        case PixelFormat::Z32:
            return rawDepth;
        default:
            return 0u;
    }
}

uint32_t Normalized32ToRawDepth(uint32_t depth32, PixelFormat fmt, const DDPIXELFORMAT& pf) noexcept {
    switch (fmt) {
        case PixelFormat::Z16:
            return static_cast<uint32_t>(
                (static_cast<uint64_t>(depth32) * 0xFFFFu + 0x7FFFFFFFu) / 0xFFFFFFFFu
            );
        case PixelFormat::Z24: {
            const uint32_t z24 = static_cast<uint32_t>(
                (static_cast<uint64_t>(depth32) * 0x00FFFFFFu + 0x7FFFFFFFu) / 0xFFFFFFFFu
            );
            return z24 & 0x00FFFFFFu;
        }
        case PixelFormat::Z24X8: {
            const uint32_t z24 = static_cast<uint32_t>(
                (static_cast<uint64_t>(depth32) * 0x00FFFFFFu + 0x7FFFFFFFu) / 0xFFFFFFFFu
            );
            return IsZ24HighShifted(pf) ? (z24 << 8) : (z24 & 0x00FFFFFFu);
        }
        case PixelFormat::Z32:
            return depth32;
        default:
            return 0u;
    }
}

Rgba8 RawPixelToRgba8(uint32_t rawPixel, PixelFormat fmt, const DDPIXELFORMAT& pf, const DDCOLORKEY* srcColorKey) noexcept {
    Rgba8 out{0, 0, 0, 255};

    switch (fmt) {
        case PixelFormat::R5G6B5:
            out.r = Expand5To8((rawPixel >> 11) & 0x1Fu);
            out.g = Expand6To8((rawPixel >> 5) & 0x3Fu);
            out.b = Expand5To8(rawPixel & 0x1Fu);
            out.a = 255u;
            break;
        case PixelFormat::X1R5G5B5:
            out.r = Expand5To8((rawPixel >> 10) & 0x1Fu);
            out.g = Expand5To8((rawPixel >> 5) & 0x1Fu);
            out.b = Expand5To8(rawPixel & 0x1Fu);
            out.a = 255u;
            break;
        case PixelFormat::A1R5G5B5:
            out.r = Expand5To8((rawPixel >> 10) & 0x1Fu);
            out.g = Expand5To8((rawPixel >> 5) & 0x1Fu);
            out.b = Expand5To8(rawPixel & 0x1Fu);
            out.a = Expand1To8((rawPixel >> 15) & 0x1u);
            break;
        case PixelFormat::A4R4G4B4:
            out.a = Expand4To8((rawPixel >> 12) & 0xFu);
            out.r = Expand4To8((rawPixel >> 8) & 0xFu);
            out.g = Expand4To8((rawPixel >> 4) & 0xFu);
            out.b = Expand4To8(rawPixel & 0xFu);
            break;
        case PixelFormat::R8G8B8:
            out.r = static_cast<uint8_t>((rawPixel >> 16) & 0xFFu);
            out.g = static_cast<uint8_t>((rawPixel >> 8) & 0xFFu);
            out.b = static_cast<uint8_t>(rawPixel & 0xFFu);
            out.a = 255u;
            break;
        case PixelFormat::B8G8R8:
            out.r = static_cast<uint8_t>(rawPixel & 0xFFu);
            out.g = static_cast<uint8_t>((rawPixel >> 8) & 0xFFu);
            out.b = static_cast<uint8_t>((rawPixel >> 16) & 0xFFu);
            out.a = 255u;
            break;
        case PixelFormat::X8R8G8B8:
            out.r = static_cast<uint8_t>((rawPixel >> 16) & 0xFFu);
            out.g = static_cast<uint8_t>((rawPixel >> 8) & 0xFFu);
            out.b = static_cast<uint8_t>(rawPixel & 0xFFu);
            out.a = 255u;
            break;
        case PixelFormat::A8R8G8B8:
            out.a = static_cast<uint8_t>((rawPixel >> 24) & 0xFFu);
            out.r = static_cast<uint8_t>((rawPixel >> 16) & 0xFFu);
            out.g = static_cast<uint8_t>((rawPixel >> 8) & 0xFFu);
            out.b = static_cast<uint8_t>(rawPixel & 0xFFu);
            break;
        case PixelFormat::GenericRgb16:
        case PixelFormat::GenericRgb24:
        case PixelFormat::GenericRgb32:
            out.r = ExtractChannel8(rawPixel, AnalyzeMask(pf.dwRBitMask));
            out.g = ExtractChannel8(rawPixel, AnalyzeMask(pf.dwGBitMask));
            out.b = ExtractChannel8(rawPixel, AnalyzeMask(pf.dwBBitMask));
            if ((pf.dwFlags & kDDPF_ALPHAPIXELS) != 0u && pf.dwRGBAlphaBitMask != 0u) {
                out.a = ExtractChannel8(rawPixel, AnalyzeMask(pf.dwRGBAlphaBitMask));
            } else {
                out.a = 255u;
            }
            break;
        case PixelFormat::Z16: {
            const uint32_t z16 = rawPixel & 0xFFFFu;
            const uint8_t v = static_cast<uint8_t>((z16 * 255u + 32767u) / 65535u);
            out = {v, v, v, 255u};
            break;
        }
        case PixelFormat::Z24: {
            const uint32_t z24 = rawPixel & 0x00FFFFFFu;
            const uint8_t v = static_cast<uint8_t>((static_cast<uint64_t>(z24) * 255u + 0x7FFFFFu) / 0x00FFFFFFu);
            out = {v, v, v, 255u};
            break;
        }
        case PixelFormat::Z24X8: {
            const uint32_t z24 = IsZ24HighShifted(pf) ? ((rawPixel >> 8) & 0x00FFFFFFu) : (rawPixel & 0x00FFFFFFu);
            const uint8_t v = static_cast<uint8_t>((static_cast<uint64_t>(z24) * 255u + 0x7FFFFFu) / 0x00FFFFFFu);
            out = {v, v, v, 255u};
            break;
        }
        case PixelFormat::Z32: {
            const uint8_t v = static_cast<uint8_t>((static_cast<uint64_t>(rawPixel) * 255u + 0x7FFFFFFFu) / 0xFFFFFFFFu);
            out = {v, v, v, 255u};
            break;
        }
        case PixelFormat::Unknown:
        default:
            out = {0, 0, 0, 0};
            break;
    }

    if (srcColorKey != nullptr && MatchesColorKey(rawPixel, fmt, pf, *srcColorKey)) {
        out.a = 0u;
    }
    return out;
}

uint32_t Rgba8ToRawPixel(Rgba8 px, PixelFormat fmt, const DDPIXELFORMAT& pf) noexcept {
    switch (fmt) {
        case PixelFormat::R5G6B5:
            return (Quantize8To5(px.r) << 11) |
                   (Quantize8To6(px.g) << 5) |
                   Quantize8To5(px.b);
        case PixelFormat::X1R5G5B5:
            return (Quantize8To5(px.r) << 10) |
                   (Quantize8To5(px.g) << 5) |
                   Quantize8To5(px.b);
        case PixelFormat::A1R5G5B5:
            return (Quantize8To1(px.a) << 15) |
                   (Quantize8To5(px.r) << 10) |
                   (Quantize8To5(px.g) << 5) |
                   Quantize8To5(px.b);
        case PixelFormat::A4R4G4B4:
            return (Quantize8To4(px.a) << 12) |
                   (Quantize8To4(px.r) << 8) |
                   (Quantize8To4(px.g) << 4) |
                   Quantize8To4(px.b);
        case PixelFormat::R8G8B8:
            return (static_cast<uint32_t>(px.r) << 16) |
                   (static_cast<uint32_t>(px.g) << 8) |
                   static_cast<uint32_t>(px.b);
        case PixelFormat::B8G8R8:
            return (static_cast<uint32_t>(px.b) << 16) |
                   (static_cast<uint32_t>(px.g) << 8) |
                   static_cast<uint32_t>(px.r);
        case PixelFormat::X8R8G8B8:
            return (static_cast<uint32_t>(px.r) << 16) |
                   (static_cast<uint32_t>(px.g) << 8) |
                   static_cast<uint32_t>(px.b);
        case PixelFormat::A8R8G8B8:
            return (static_cast<uint32_t>(px.a) << 24) |
                   (static_cast<uint32_t>(px.r) << 16) |
                   (static_cast<uint32_t>(px.g) << 8) |
                   static_cast<uint32_t>(px.b);
        case PixelFormat::GenericRgb16:
        case PixelFormat::GenericRgb24:
        case PixelFormat::GenericRgb32: {
            uint32_t raw = PackChannel8(px.r, AnalyzeMask(pf.dwRBitMask)) |
                           PackChannel8(px.g, AnalyzeMask(pf.dwGBitMask)) |
                           PackChannel8(px.b, AnalyzeMask(pf.dwBBitMask));
            if ((pf.dwFlags & kDDPF_ALPHAPIXELS) != 0u && pf.dwRGBAlphaBitMask != 0u) {
                raw |= PackChannel8(px.a, AnalyzeMask(pf.dwRGBAlphaBitMask));
            }
            return raw;
        }
        case PixelFormat::Z16: {
            const uint32_t v = px.r;
            return (v << 8) | v;
        }
        case PixelFormat::Z24: {
            const uint32_t v = px.r;
            return (v << 16) | (v << 8) | v;
        }
        case PixelFormat::Z24X8: {
            const uint32_t v = px.r;
            const uint32_t z24 = (v << 16) | (v << 8) | v;
            return IsZ24HighShifted(pf) ? (z24 << 8) : z24;
        }
        case PixelFormat::Z32: {
            const uint32_t v = px.r;
            return (v << 24) | (v << 16) | (v << 8) | v;
        }
        case PixelFormat::Unknown:
        default:
            return 0u;
    }
}

bool ConvertToRgba8(
    const ConstSurfaceBufferView& src,
    uint8_t* dstRgba8,
    uint32_t dstPitch,
    const DDCOLORKEY* srcColorKey
) noexcept {
    if (!src.data || !dstRgba8 || src.width == 0u || src.height == 0u ||
        src.format == PixelFormat::Unknown || dstPitch < src.width * 4u) {
        return false;
    }
    const uint32_t minSrcPitch = src.width * PixelFormatBytesPerPixel(src.format);
    if (src.pitch < minSrcPitch) {
        return false;
    }

    const auto* srcBase = static_cast<const uint8_t*>(src.data);
    for (uint32_t y = 0; y < src.height; ++y) {
        const uint8_t* srcRow = srcBase + static_cast<size_t>(y) * src.pitch;
        uint8_t* dstRow = dstRgba8 + static_cast<size_t>(y) * dstPitch;
        for (uint32_t x = 0; x < src.width; ++x) {
            const uint32_t raw = ReadRawPixel(srcRow, x, src.format);
            const Rgba8 rgba = RawPixelToRgba8(raw, src.format, src.ddpf, srcColorKey);
            dstRow[static_cast<size_t>(x) * 4u + 0u] = rgba.r;
            dstRow[static_cast<size_t>(x) * 4u + 1u] = rgba.g;
            dstRow[static_cast<size_t>(x) * 4u + 2u] = rgba.b;
            dstRow[static_cast<size_t>(x) * 4u + 3u] = rgba.a;
        }
    }
    return true;
}

bool ConvertFromRgba8(
    const uint8_t* srcRgba8,
    uint32_t srcPitch,
    const SurfaceBufferView& dst
) noexcept {
    if (!srcRgba8 || !dst.data || dst.width == 0u || dst.height == 0u ||
        dst.format == PixelFormat::Unknown || srcPitch < dst.width * 4u) {
        return false;
    }
    const uint32_t minDstPitch = dst.width * PixelFormatBytesPerPixel(dst.format);
    if (dst.pitch < minDstPitch) {
        return false;
    }

    auto* dstBase = static_cast<uint8_t*>(dst.data);
    for (uint32_t y = 0; y < dst.height; ++y) {
        const uint8_t* srcRow = srcRgba8 + static_cast<size_t>(y) * srcPitch;
        uint8_t* dstRow = dstBase + static_cast<size_t>(y) * dst.pitch;
        for (uint32_t x = 0; x < dst.width; ++x) {
            const Rgba8 rgba{
                srcRow[static_cast<size_t>(x) * 4u + 0u],
                srcRow[static_cast<size_t>(x) * 4u + 1u],
                srcRow[static_cast<size_t>(x) * 4u + 2u],
                srcRow[static_cast<size_t>(x) * 4u + 3u],
            };
            WriteRawPixel(dstRow, x, dst.format, Rgba8ToRawPixel(rgba, dst.format, dst.ddpf));
        }
    }
    return true;
}

bool SoftwareColorFill(const SurfaceBufferView& dst, const RECT& dstRect, uint32_t nativeFillValue) noexcept {
    if (!dst.data || dst.format == PixelFormat::Unknown) {
        return false;
    }
    if (!ValidateRect(dstRect, dst.width, dst.height)) {
        return false;
    }
    const uint32_t bppBytes = PixelFormatBytesPerPixel(dst.format);
    if (bppBytes == 0u || dst.pitch < dst.width * bppBytes) {
        return false;
    }

    auto* dstBase = static_cast<uint8_t*>(dst.data);
    const uint32_t x0 = static_cast<uint32_t>(dstRect.left);
    const uint32_t x1 = static_cast<uint32_t>(dstRect.right);
    const uint32_t y0 = static_cast<uint32_t>(dstRect.top);
    const uint32_t y1 = static_cast<uint32_t>(dstRect.bottom);

    for (uint32_t y = y0; y < y1; ++y) {
        uint8_t* row = dstBase + static_cast<size_t>(y) * dst.pitch;
        for (uint32_t x = x0; x < x1; ++x) {
            WriteRawPixel(row, x, dst.format, nativeFillValue);
        }
    }
    return true;
}

bool SoftwareBlt(const SurfaceBufferView& dst, const ConstSurfaceBufferView& src, const SoftwareBltParams& params) noexcept {
    if (!dst.data || !src.data || dst.format == PixelFormat::Unknown || src.format == PixelFormat::Unknown) {
        return false;
    }
    if (!ValidateRect(params.dstRect, dst.width, dst.height) ||
        !ValidateRect(params.srcRect, src.width, src.height)) {
        return false;
    }

    const uint32_t dstBpp = PixelFormatBytesPerPixel(dst.format);
    const uint32_t srcBpp = PixelFormatBytesPerPixel(src.format);
    if (dstBpp == 0u || srcBpp == 0u || dst.pitch < dst.width * dstBpp || src.pitch < src.width * srcBpp) {
        return false;
    }

    const uint32_t dstW = static_cast<uint32_t>(params.dstRect.right - params.dstRect.left);
    const uint32_t dstH = static_cast<uint32_t>(params.dstRect.bottom - params.dstRect.top);
    const uint32_t srcW = static_cast<uint32_t>(params.srcRect.right - params.srcRect.left);
    const uint32_t srcH = static_cast<uint32_t>(params.srcRect.bottom - params.srcRect.top);

    auto* dstBase = static_cast<uint8_t*>(dst.data);
    const auto* srcBase = static_cast<const uint8_t*>(src.data);

    const bool sameFormat = AreFormatsIdentical(dst.format, dst.ddpf, src.format, src.ddpf);
    const bool sameSize = (dstW == srcW) && (dstH == srcH);
    const bool bothDepth = IsDepthFormat(dst.format) && IsDepthFormat(src.format);

    // Fast path: 1:1 non-mirrored, non-colorkeyed same-format copy (non-overlapping buffers).
    if (sameFormat && sameSize && !params.useSrcColorKey && !params.mirrorLeftRight && !params.mirrorUpDown &&
        dst.data != src.data) {
        const size_t rowBytes = static_cast<size_t>(dstW) * dstBpp;
        for (uint32_t dy = 0; dy < dstH; ++dy) {
            const uint8_t* sRow = srcBase + static_cast<size_t>(params.srcRect.top + static_cast<LONG>(dy)) * src.pitch +
                                  static_cast<size_t>(params.srcRect.left) * srcBpp;
            uint8_t* dRow = dstBase + static_cast<size_t>(params.dstRect.top + static_cast<LONG>(dy)) * dst.pitch +
                            static_cast<size_t>(params.dstRect.left) * dstBpp;
            std::memcpy(dRow, sRow, rowBytes);
        }
        return true;
    }

    const bool useBilinear = (params.filter == BltFilter::Bilinear) && !sameSize &&
                             !params.useSrcColorKey && !IsDepthFormat(src.format) && !IsDepthFormat(dst.format);

    if (useBilinear) {
        const double scaleX = static_cast<double>(srcW) / static_cast<double>(dstW);
        const double scaleY = static_cast<double>(srcH) / static_cast<double>(dstH);

        for (uint32_t dy = 0; dy < dstH; ++dy) {
            const double sampleDy = params.mirrorUpDown
                ? (static_cast<double>(dstH - 1u - dy) + 0.5)
                : (static_cast<double>(dy) + 0.5);
            double syF = sampleDy * scaleY - 0.5;
            syF = std::clamp(syF, 0.0, static_cast<double>(srcH - 1u));
            const uint32_t sy0 = static_cast<uint32_t>(syF);
            const uint32_t sy1 = std::min<uint32_t>(sy0 + 1u, srcH - 1u);
            const uint32_t fy = static_cast<uint32_t>(std::lround((syF - static_cast<double>(sy0)) * 256.0));

            const uint8_t* sRow0 = srcBase + static_cast<size_t>(params.srcRect.top + static_cast<LONG>(sy0)) * src.pitch;
            const uint8_t* sRow1 = srcBase + static_cast<size_t>(params.srcRect.top + static_cast<LONG>(sy1)) * src.pitch;
            uint8_t* dRow = dstBase + static_cast<size_t>(params.dstRect.top + static_cast<LONG>(dy)) * dst.pitch;

            for (uint32_t dx = 0; dx < dstW; ++dx) {
                const double sampleDx = params.mirrorLeftRight
                    ? (static_cast<double>(dstW - 1u - dx) + 0.5)
                    : (static_cast<double>(dx) + 0.5);
                double sxF = sampleDx * scaleX - 0.5;
                sxF = std::clamp(sxF, 0.0, static_cast<double>(srcW - 1u));
                const uint32_t sx0 = static_cast<uint32_t>(sxF);
                const uint32_t sx1 = std::min<uint32_t>(sx0 + 1u, srcW - 1u);
                const uint32_t fx = static_cast<uint32_t>(std::lround((sxF - static_cast<double>(sx0)) * 256.0));

                const uint32_t ux0 = static_cast<uint32_t>(params.srcRect.left) + sx0;
                const uint32_t ux1 = static_cast<uint32_t>(params.srcRect.left) + sx1;

                const Rgba8 c00 = RawPixelToRgba8(ReadRawPixel(sRow0, ux0, src.format), src.format, src.ddpf, nullptr);
                const Rgba8 c10 = RawPixelToRgba8(ReadRawPixel(sRow0, ux1, src.format), src.format, src.ddpf, nullptr);
                const Rgba8 c01 = RawPixelToRgba8(ReadRawPixel(sRow1, ux0, src.format), src.format, src.ddpf, nullptr);
                const Rgba8 c11 = RawPixelToRgba8(ReadRawPixel(sRow1, ux1, src.format), src.format, src.ddpf, nullptr);

                const Rgba8 blended{
                    BilinearChannel(c00.r, c10.r, c01.r, c11.r, fx, fy),
                    BilinearChannel(c00.g, c10.g, c01.g, c11.g, fx, fy),
                    BilinearChannel(c00.b, c10.b, c01.b, c11.b, fx, fy),
                    BilinearChannel(c00.a, c10.a, c01.a, c11.a, fx, fy),
                };

                WriteRawPixel(
                    dRow,
                    static_cast<uint32_t>(params.dstRect.left) + dx,
                    dst.format,
                    Rgba8ToRawPixel(blended, dst.format, dst.ddpf)
                );
            }
        }
        return true;
    }

    // Nearest-neighbor copy / stretch / format-convert / colorkey / depth-convert path.
    for (uint32_t dy = 0; dy < dstH; ++dy) {
        const uint32_t mappedDy = params.mirrorUpDown ? (dstH - 1u - dy) : dy;
        const uint32_t sy = static_cast<uint32_t>((static_cast<uint64_t>(mappedDy) * srcH) / dstH);
        const uint8_t* sRow = srcBase + static_cast<size_t>(params.srcRect.top + static_cast<LONG>(sy)) * src.pitch;
        uint8_t* dRow = dstBase + static_cast<size_t>(params.dstRect.top + static_cast<LONG>(dy)) * dst.pitch;

        for (uint32_t dx = 0; dx < dstW; ++dx) {
            const uint32_t mappedDx = params.mirrorLeftRight ? (dstW - 1u - dx) : dx;
            const uint32_t sx = static_cast<uint32_t>((static_cast<uint64_t>(mappedDx) * srcW) / dstW);
            const uint32_t rawSrc = ReadRawPixel(sRow, static_cast<uint32_t>(params.srcRect.left) + sx, src.format);

            if (params.useSrcColorKey && MatchesColorKey(rawSrc, src.format, src.ddpf, params.srcColorKey)) {
                continue;
            }

            uint32_t rawDst = 0u;
            if (sameFormat) {
                rawDst = rawSrc;
            } else if (bothDepth) {
                const uint32_t d32 = RawDepthToNormalized32(rawSrc, src.format, src.ddpf);
                rawDst = Normalized32ToRawDepth(d32, dst.format, dst.ddpf);
            } else {
                const Rgba8 rgba = RawPixelToRgba8(rawSrc, src.format, src.ddpf, nullptr);
                rawDst = Rgba8ToRawPixel(rgba, dst.format, dst.ddpf);
            }

            WriteRawPixel(dRow, static_cast<uint32_t>(params.dstRect.left) + dx, dst.format, rawDst);
        }
    }

    return true;
}

} // namespace bw::dx7
