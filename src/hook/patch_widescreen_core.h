#pragma once

#include "common/bw_config.h"
#include "common/bw_signatures.h"
#include "hook/bw_design_space.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace bw {

// Verified struct offsets for InitializeFonts physical resolution lookup (RU = EN v1.1.2.178).
inline constexpr size_t kAppDisplayDeviceOffset = 0xB4u;
inline constexpr size_t kAppFullscreenFlagOffset = 0xC5u;
inline constexpr size_t kAppClientWidthOffset = 0xE8u;
inline constexpr size_t kAppClientHeightOffset = 0xECu;
inline constexpr size_t kDisplayWidthOffset = 0x20u;
inline constexpr size_t kDisplayHeightOffset = 0x24u;

inline constexpr uint32_t kMaxValidPhysicalDim = 16384u;

struct EffectiveRenderResolution {
    uint32_t width = 0;
    uint32_t height = 0;
    bool valid = false;
    bool overrideDisplayDevice = false;
};

// Verified EventDispatcher mouse event type constants and axis identifiers.
inline constexpr uint32_t kEventTypeMouseAxis = 5u;
inline constexpr uint32_t kEventTypeMouseButtonMin = 6u;
inline constexpr uint32_t kEventTypeMouseButtonMax = 8u;
inline constexpr uint32_t kMouseAxisX = 0x80000000u;
inline constexpr uint32_t kMouseAxisY = 0x80000001u;

// Explicitly excluded site (uses 1/800 alongside physical height [eax+0xEC]).
inline constexpr uint32_t kExcludedPhysicalHeightScaleVa = 0x006418EFu;

// Main RenderFrame IDirect3DDevice7::Clear Flags byte (6A 02 -> 6A 03).
inline constexpr uint8_t kStockRenderClearFlags = 0x02u;   // D3DCLEAR_ZBUFFER
inline constexpr uint8_t kPatchedRenderClearFlags = 0x03u; // D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER

// Verified CBinkPlayer struct offsets (RU = EN v1.1.2.178, 0x006BC650 / 0x006BCC70 / 0x006BD680).
inline constexpr size_t kBinkPlayerHandleOffset = 0x14u;     // HBINK (uint32_t width at +0, height at +4)
inline constexpr size_t kBinkPlayerRectOffset = 0x28u;       // float[4] {left, top, right, bottom} in design space
inline constexpr size_t kBinkPlayerFullscreenOffset = 0x38u; // uint8_t isFullscreen (1 for Intro2, 0 for Bunker panels)

struct BinkVideoRectF {
    float left = 0.0f;
    float top = 0.0f;
    float right = 800.0f;
    float bottom = 600.0f;
};
static_assert(sizeof(BinkVideoRectF) == 16, "BinkVideoRectF must match 4-float CBinkPlayer rect");

// Retail engine event payloads passed by HandleMessage to EventDispatcher.
struct AxisEvent {
    uint32_t axis = 0;
    float value = 0.0f;
};
static_assert(sizeof(AxisEvent) == 8, "AxisEvent layout must match retail 8-byte payload");

struct ButtonEvent {
    uint32_t button = 0;
    float x = 0.0f;
    float y = 0.0f;
    uint8_t state = 0;
    uint8_t pad[3]{};
};
static_assert(sizeof(ButtonEvent) == 16, "ButtonEvent layout must match retail 16-byte payload");

// Nine Tahoma CreateFontA return offsets inside InitializeFonts (identical in RU & EN).
struct TahomaFontSite {
    uintptr_t returnOffset = 0;
    int baseHeight = 0;
};

inline constexpr std::array<TahomaFontSite, 9> kTahomaFontSites{{
    {0x19Bu, 14},
    {0x205u, 14},
    {0x26Fu, 24},
    {0x2D7u, 24},
    {0x343u, 12},
    {0x3ABu, 12},
    {0x419u, 30},
    {0x483u, 19},
    {0x4E5u, 19},
}};

// Group of whitelisted x87 disp32 operand sites sharing a single AoB-resolved function anchor.
struct WidescreenX87Group {
    const char* name = nullptr;
    const sig::SignatureSpec* signature = nullptr;
    int32_t entryDelta = 0;
    const X87OperandSite* sites = nullptr;
    size_t siteCount = 0;
};

// Returns the complete whitelisted Slice 3A x87 disp32 redirection table (145 sites,
// strictly excluding 0x6418EF). Shared by runtime installation and offline RU+EN PE32 tests.
std::span<const WidescreenX87Group> GetWidescreenX87Groups();

// Returns true when `returnAddress` matches one of the 4 HandleMessage -> EventDispatcher sites.
bool IsHandleMessageDispatchReturn(
    uintptr_t returnAddress,
    const std::array<uintptr_t, 4>& allowedReturns
);

// Rescales an AxisEvent copy in-place by (designW / 800, designH / 600).
// Returns true if axis was mouse X (0x80000000) or mouse Y (0x80000001).
bool RescaleAxisEvent(AxisEvent& ev, float designW, float designH);

// Rescales a ButtonEvent copy in-place by (designW / 800, designH / 600).
void RescaleButtonEvent(ButtonEvent& ev, float designW, float designH);

// Pure dispatch helper: copies mouse AxisEvent/ButtonEvent into a caller-owned local buffer
// before rescaling so double-dispatched wheel stack buffers are never double-scaled.
// Returns the pointer that should be forwarded to the original EventDispatcher.
void* PrepareEventDispatcherPayload(
    uint32_t eventType,
    void* eventData,
    uintptr_t returnAddress,
    const std::array<uintptr_t, 4>& allowedReturns,
    const DesignSpace& ds,
    AxisEvent& localAxisOut,
    ButtonEvent& localButtonOut
);

// Resolves authoritative physical render dimensions for InitializeFonts.
// In non-exclusive mode (app+0xC5 == 0), valid client dimensions (app+0xE8/+0xEC) override
// [app+0xB4]+0x20/+0x24 so borderless/windowed runs match the real client window even when
// registry DisplayModeWidth/Height still holds 800x600. Exclusive fullscreen preserves
// [app+0xB4]+0x20/+0x24 verbatim.
EffectiveRenderResolution ResolveEffectiveRenderResolution(
    bool isExclusiveFullscreen,
    int32_t clientW,
    int32_t clientH,
    int32_t displayDeviceW,
    int32_t displayDeviceH
);

// RAII guard that temporarily synchronizes [displayDevice+0x20/+0x24] to the effective
// non-exclusive client render dimensions across originalInitializeFonts and restores the
// original fields immediately on scope exit.
class ScopedDisplayDeviceSizeGuard {
public:
    ScopedDisplayDeviceSizeGuard(void* displayDevice, bool apply, int32_t width, int32_t height);
    ~ScopedDisplayDeviceSizeGuard();

    ScopedDisplayDeviceSizeGuard(const ScopedDisplayDeviceSizeGuard&) = delete;
    ScopedDisplayDeviceSizeGuard& operator=(const ScopedDisplayDeviceSizeGuard&) = delete;

    bool Active() const noexcept { return active_; }

private:
    void* displayDevice_ = nullptr;
    int32_t origWidth_ = 0;
    int32_t origHeight_ = 0;
    bool active_ = false;
};

// Computes rescaled CreateFontA cHeight for the 9 Tahoma call sites inside InitializeFonts,
// preserving the sign of `originalHeight` and leaving non-matching callers untouched.
int ScaleCreateFontHeight(
    uintptr_t returnAddress,
    uintptr_t initializeFontsAddr,
    int originalHeight,
    uint32_t physicalW,
    uint32_t physicalH,
    const DesignSpace& ds
);

// Validates "8B 3D <disp32>" (mov edi, [IAT CreateFontA]) at InitializeFonts + 0x181
// and returns the original IAT slot virtual address.
std::optional<uint32_t> VerifyCreateFontMovSite(const uint8_t* movBytes, size_t availableBytes);

// Exact byte length of the CDXFont::FormatLine glyph X-origin instruction sequence (0x00631ED5).
inline constexpr size_t kFontGlyphXOriginPatchSize = 31u;

// Validates the stock 31-byte glyph X-origin sequence (fild originX; sub esp,8; fadd cursorX;
// fdiv scaleX; fstp; call floor; fmul scaleX; fstp) and produces the 31-byte fixed sequence
// (sub esp,8; fld cursorX; fdiv scaleX; fstp; call floor; fiadd originX; fmul scaleX; fstp)
// with the floor rel32 adjusted by +3 bytes to preserve the exact call target on RU & EN builds.
bool BuildFontGlyphXOriginPatch(
    const uint8_t* origBytes,
    size_t availableBytes,
    std::array<uint8_t, kFontGlyphXOriginPatchSize>& outPatched
);

// Installs the standalone CDXFont::FormatLine glyph X-origin unit-mismatch fix (runs at any
// resolution > 800x600, regardless of WidescreenHud setting).
bool InstallFontGlyphSpacingFix();

// Restores the original 31 bytes of CDXFont::FormatLine.
void UninstallFontGlyphSpacingFix();

// Byte stride of each baked CUICaption GlyphQuad ({x0, y0, x1, y1, u0, v0, u1, v1}).
inline constexpr size_t kUiCaptionGlyphQuadStride = 0x20u;

// Rescales pre-baked normalized [0..1] UVs (+0x10..+0x1C) of every 32-byte GlyphQuad in
// [quadsBegin, quadsEnd) by (recordedAtlasSize / currentAtlasSize) after CDXFont::GrowAtlas
// doubles the shared glyph atlas texture and relocates prior glyphs into quadrant 0 [0..0.5].
bool RescaleCaptionGlyphQuads(
    uint8_t* quadsBegin,
    uint8_t* quadsEnd,
    int32_t recordedAtlasSize,
    int32_t currentAtlasSize
) noexcept;

// Validates both stock `cmp dword ptr [esi+0xC], 0x400` cap sites inside CDXFont::AllocAtlasSlot
// (+0x64 and +0xA0) prior to raising the max atlas limit from 2048x2048 to 4096x4096.
bool VerifyFontAtlasCapPatchSites(const uint8_t* allocFuncBytes, size_t availableBytes) noexcept;

// Installs the standalone CDXFont / CUICaption glyph-atlas growth UV-invariance fix,
// pre-sizes the atlas before first high-DPI bake, and raises the 4K cap to 4096x4096.
bool InstallFontAtlasFix();

// Restores CDXFont::AllocAtlasSlot cap bytes and removes CUICaption hooks.
void UninstallFontAtlasFix();

// Validates "6A 02" (push D3DCLEAR_ZBUFFER) at RENDER_CLEAR_CALL + 0x11.
bool VerifyRenderClearPushSite(const uint8_t* pushBytes, size_t availableBytes);

// Computes the design-space target rectangle for fullscreen CBinkPlayer playback so
// CBinkPlayer::Render's physicalW/ds.w and physicalH/ds.h scaling produces either an
// aspect-preserving full-screen fit (VideoScaling::Fit) or a native 1:1 centered box
// (VideoScaling::Center, clamped to the viewport if smaller than the video).
BinkVideoRectF ComputeFullscreenBinkRect(
    VideoScaling scaling,
    uint32_t videoW,
    uint32_t videoH,
    uint32_t physicalW,
    uint32_t physicalH,
    const DesignSpace& ds
);

// Returns a const reference to the active process-stable DesignSpace instance.
const DesignSpace& GetActiveDesignSpace();

// Installs Slice 3A widescreen DesignSpace, mouse EventDispatcher, x87 disp32 redirects,
// InitializeFonts/CreateFontA scaling, and D3DCLEAR_TARGET pillarbox clear when cfg.widescreenHud is true.
bool InstallWidescreenCorePatch(const Config& cfg);

// Restores all patched instructions/bytes, removes hooks, and resets DesignSpace to 800x600.
void UninstallWidescreenCorePatch();

} // namespace bw
