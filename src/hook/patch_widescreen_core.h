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
inline constexpr size_t kDisplayWidthOffset = 0x20u;
inline constexpr size_t kDisplayHeightOffset = 0x24u;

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

// Validates "6A 02" (push D3DCLEAR_ZBUFFER) at RENDER_CLEAR_CALL + 0x11.
bool VerifyRenderClearPushSite(const uint8_t* pushBytes, size_t availableBytes);

// Returns a const reference to the active process-stable DesignSpace instance.
const DesignSpace& GetActiveDesignSpace();

// Installs Slice 3A widescreen DesignSpace, mouse EventDispatcher, x87 disp32 redirects,
// InitializeFonts/CreateFontA scaling, and D3DCLEAR_TARGET pillarbox clear when cfg.widescreenHud is true.
bool InstallWidescreenCorePatch(const Config& cfg);

// Restores all patched instructions/bytes, removes hooks, and resets DesignSpace to 800x600.
void UninstallWidescreenCorePatch();

} // namespace bw
