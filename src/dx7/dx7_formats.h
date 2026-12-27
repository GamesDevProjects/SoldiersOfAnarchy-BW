#pragma once

#include "dx7/dx7_abi.h"

#include <dxgiformat.h>

#include <cstdint>

namespace bw::dx7 {

// Additional DirectDraw 7 Blt / DDFX flags used by soa.exe and Blt helpers.
constexpr DWORD kDDBLT_KEYDEST = 0x00002000u;
constexpr DWORD kDDBLT_KEYDESTOVERRIDE = 0x00004000u;
constexpr DWORD kDDBLT_DONOTWAIT = 0x08000000u;

constexpr DWORD kDDBLTFX_MIRRORLEFTRIGHT = 0x00000002u;
constexpr DWORD kDDBLTFX_MIRRORUPDOWN = 0x00000004u;

constexpr DWORD kDDBLTFAST_NOCOLORKEY = 0x00000000u;
constexpr DWORD kDDBLTFAST_SRCCOLORKEY = 0x00000001u;
constexpr DWORD kDDBLTFAST_DESTCOLORKEY = 0x00000002u;
constexpr DWORD kDDBLTFAST_WAIT = 0x00000010u;
constexpr DWORD kDDBLTFAST_DONOTWAIT = 0x00000020u;

enum class PixelFormat : uint32_t {
    Unknown = 0,
    R5G6B5,
    X1R5G5B5,
    A1R5G5B5,
    A4R4G4B4,
    R8G8B8,       // 24-bit RGB888 (R=0xFF0000, G=0xFF00, B=0xFF; little-endian B,G,R byte order)
    B8G8R8,       // 24-bit BGR888 (R=0xFF, G=0xFF00, B=0xFF0000; little-endian R,G,B byte order)
    X8R8G8B8,
    A8R8G8B8,
    GenericRgb16, // 16-bit DDPF_RGB with non-standard bitmasks stored in DDPIXELFORMAT
    GenericRgb24, // 24-bit DDPF_RGB with non-standard bitmasks stored in DDPIXELFORMAT
    GenericRgb32, // 32-bit DDPF_RGB with non-standard bitmasks stored in DDPIXELFORMAT
    Z16,
    Z24,    // 24-bit packed depth (3 bytes/pixel)
    Z24X8,  // 32-bit container with 24-bit depth (4 bytes/pixel, mask 0x00FFFFFF or 0xFFFFFF00)
    Z32,
};

enum class BltFilter : uint32_t {
    Nearest = 0,
    Bilinear = 1,
};

struct Rgba8 {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};
static_assert(sizeof(Rgba8) == 4, "Rgba8 must be 4 bytes");

struct SurfaceBufferView {
    void* data = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t pitch = 0;
    PixelFormat format = PixelFormat::Unknown;
    DDPIXELFORMAT ddpf{};
};

struct ConstSurfaceBufferView {
    const void* data = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t pitch = 0;
    PixelFormat format = PixelFormat::Unknown;
    DDPIXELFORMAT ddpf{};
};

struct SoftwareBltParams {
    RECT dstRect{};
    RECT srcRect{};
    bool useSrcColorKey = false;
    DDCOLORKEY srcColorKey{};
    bool mirrorLeftRight = false;
    bool mirrorUpDown = false;
    BltFilter filter = BltFilter::Nearest;
};

// Format identification, construction, and metrics.
PixelFormat IdentifyPixelFormat(const DDPIXELFORMAT& pf) noexcept;
DDPIXELFORMAT MakePixelFormat(PixelFormat fmt) noexcept;
uint32_t PixelFormatBytesPerPixel(PixelFormat fmt) noexcept;
uint32_t PixelFormatBitCount(PixelFormat fmt) noexcept;
uint32_t ComputeAlignedPitch(uint32_t width, PixelFormat fmt) noexcept;
bool IsDepthFormat(PixelFormat fmt) noexcept;
bool HasAlphaChannel(PixelFormat fmt) noexcept;
bool HasAlphaChannel(PixelFormat fmt, const DDPIXELFORMAT& pf) noexcept;
DXGI_FORMAT PixelFormatToDxgi(PixelFormat fmt) noexcept;
uint32_t PixelFormatColorKeyMask(PixelFormat fmt, const DDPIXELFORMAT& pf) noexcept;

// Single-pixel raw read/write and RGBA8 conversion.
uint32_t ReadRawPixel(const uint8_t* row, uint32_t x, PixelFormat fmt) noexcept;
void WriteRawPixel(uint8_t* row, uint32_t x, PixelFormat fmt, uint32_t raw) noexcept;

bool MatchesColorKey(uint32_t rawPixel, PixelFormat fmt, const DDPIXELFORMAT& pf, const DDCOLORKEY& key) noexcept;

Rgba8 RawPixelToRgba8(uint32_t rawPixel, PixelFormat fmt, const DDPIXELFORMAT& pf, const DDCOLORKEY* srcColorKey = nullptr) noexcept;
uint32_t Rgba8ToRawPixel(Rgba8 px, PixelFormat fmt, const DDPIXELFORMAT& pf) noexcept;

// Normalized 32-bit depth helpers for Z16 / Z24 / Z24X8 / Z32 conversions.
uint32_t RawDepthToNormalized32(uint32_t rawDepth, PixelFormat fmt, const DDPIXELFORMAT& pf) noexcept;
uint32_t Normalized32ToRawDepth(uint32_t depth32, PixelFormat fmt, const DDPIXELFORMAT& pf) noexcept;

// Bulk conversion between native DirectDraw pixel buffers and packed RGBA8 (DXGI_FORMAT_R8G8B8A8_UNORM).
bool ConvertToRgba8(
    const ConstSurfaceBufferView& src,
    uint8_t* dstRgba8,
    uint32_t dstPitch,
    const DDCOLORKEY* srcColorKey = nullptr
) noexcept;

bool ConvertFromRgba8(
    const uint8_t* srcRgba8,
    uint32_t srcPitch,
    const SurfaceBufferView& dst
) noexcept;

// CPU software Blt operations.
bool SoftwareColorFill(const SurfaceBufferView& dst, const RECT& dstRect, uint32_t nativeFillValue) noexcept;
bool SoftwareBlt(const SurfaceBufferView& dst, const ConstSurfaceBufferView& src, const SoftwareBltParams& params) noexcept;

} // namespace bw::dx7
