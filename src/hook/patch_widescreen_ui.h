#pragma once

#include "common/bw_config.h"
#include "hook/bw_design_space.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace bw {

// Verified UIObject / CUIContainer struct offsets (identical in RU & EN v1.1.2.178).
inline constexpr size_t kUiAnimVelXOffset = 0x04u;
inline constexpr size_t kUiAnimVelYOffset = 0x08u;
inline constexpr size_t kUiAnimRemainingMsOffset = 0x0Cu;
inline constexpr size_t kUiAnimTargetXOffset = 0x10u;
inline constexpr size_t kUiAnimTargetYOffset = 0x14u;
inline constexpr size_t kUiParentOffset = 0x40u;
inline constexpr size_t kUiLocalXOffset = 0x5Cu;
inline constexpr size_t kUiLocalYOffset = 0x60u;
inline constexpr size_t kUiAbsXOffset = 0x64u;
inline constexpr size_t kUiAbsYOffset = 0x68u;
inline constexpr size_t kUiWidthOffset = 0x6Cu;
inline constexpr size_t kUiHeightOffset = 0x70u;

inline constexpr size_t kRootDraggedItemOffset = 0x11Cu;
inline constexpr size_t kRootFadeLayerOffset = 0x138u;
inline constexpr size_t kRootDragLayerOffset = 0x140u;

// Verified UIObject virtual table slot indices (identical in RU & EN v1.1.2.178).
inline constexpr size_t kUiVtableSlotSetPos = 3u;  // +0x0C: void __thiscall SetPos(float x, float y)
inline constexpr size_t kUiVtableSlotSetSize = 4u; // +0x10: void __thiscall SetSize(float w, float h)

// Retail RectF passed to CUIContainer::Render (left, top, right, bottom).
struct UiRectF {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
};
static_assert(sizeof(UiRectF) == 16, "UiRectF layout must match retail 16-byte RectF");

struct UiVec2 {
    float x = 0.0f;
    float y = 0.0f;
};

enum class RootScreenKind : uint8_t {
    Unknown = 0,
    Mission,
    Start,
    Bunker,
    Loading,
    Editor,
};

struct RootInitSiteSpec {
    const char* name = nullptr;
    RootScreenKind kind = RootScreenKind::Unknown;
    uint32_t returnRva = 0;
};

// All 5 verified root CUIContainer::Init call-site return RVAs (identical in RU & EN).
// Credits is a child of Start and inherits Start's centering offset automatically.
inline constexpr std::array<RootInitSiteSpec, 5> kRootInitSiteSpecs{{
    {"Mission", RootScreenKind::Mission, 0x1E8840u},
    {"Start", RootScreenKind::Start, 0x2091D7u},
    {"Bunker", RootScreenKind::Bunker, 0x116162u},
    {"Loading", RootScreenKind::Loading, 0x1FB7C3u},
    {"Editor", RootScreenKind::Editor, 0x13921Fu},
}};

struct ResolvedRootInitSites {
    uintptr_t missionRet = 0;
    uintptr_t startRet = 0;
    uintptr_t bunkerRet = 0;
    uintptr_t loadingRet = 0;
    uintptr_t editorRet = 0;
};

struct RootContainerLayout {
    bool apply = false;
    float x = 0.0f;
    float y = 0.0f;
    float width = kStockDesignWidth;
    float height = kStockDesignHeight;
    bool resizeFadeLayer = false;
};

// Returns true when DesignSpace is strictly wider or taller than stock 800x600.
bool IsWidescreenDesignSpace(const DesignSpace& ds);

// Verifies that the 5 bytes immediately preceding `returnVa` encode an x86 E8 rel32 CALL
// whose decoded target equals `expectedContainerInitVa`.
bool VerifyRootInitCallSite(
    const uint8_t* callInstrBytes,
    size_t availableBytes,
    uintptr_t returnVa,
    uintptr_t expectedContainerInitVa
);

// Classifies a CUIContainer::Init return address against the 5 verified root sites.
RootScreenKind ClassifyRootInitReturn(
    uintptr_t returnAddress,
    const ResolvedRootInitSites& sites
);

// Computes target position, size, and fade-layer policy for a root CUIContainer.
// Mission expands to (0, 0, dw, dh) with fade layer resized; Start/Bunker/Loading/Editor
// center 800x600 at ((dw-800)*0.5f, (dh-600)*0.5f); Unknown or 4:3 DesignSpace leaves untouched.
RootContainerLayout ComputeRootContainerLayout(RootScreenKind kind, const DesignSpace& ds);

// Applies a computed RootContainerLayout to `root` via virtual SetSize/SetPos (vtable +0x10/+0x0C),
// plus virtual SetSize(fade, dw, dh) on *(root + 0x138) when resizeFadeLayer is true.
void ApplyRootContainerLayout(void* root, const RootContainerLayout& layout);

// Expands the hardcoded 800x600 root clip RectF from HARDCODED_ROOT_CLIP+0x2F to (0, 0, dw, dh).
UiRectF* PrepareRootClipRect(
    UiRectF* clip,
    uintptr_t returnAddress,
    uintptr_t expectedHardcodedClipReturn,
    const DesignSpace& ds,
    UiRectF& expandedOut
);

// Adjusts (w, h) for Mission overlays (+0x264/+0x268) and DragLayer (+0x140) inside UIObject::SetSize.
UiVec2 ResolveUiSetSizeArgs(
    void* obj,
    float w,
    float h,
    uintptr_t returnAddress,
    uintptr_t missionOverlay264Ret,
    uintptr_t missionOverlay268Ret,
    uintptr_t dragLayerSizeRet,
    const DesignSpace& ds
);

// Subtracts dragLayer's absolute origin (+0x64/+0x68) from (x, y) for both Bunker drag-and-drop
// UIObject::SetPos call sites after verifying item -> layer -> root backlinks (+0x40, +0x140, +0x11C).
bool AdjustDragItemSetPos(
    void* item,
    float& x,
    float& y,
    uintptr_t returnAddress,
    uintptr_t dragInitSetPosRet,
    uintptr_t dragMoveSetPosRet,
    const DesignSpace& ds
);

// Replaces the hardcoded 600.0f Y coordinate passed to UIObject::SetPos by MovieStripeOut
// (0x004E33A0 -> ret 0x004E33B2) with ds.h when widescreen DesignSpace is active.
bool AdjustMovieStripeOutSetPos(
    float& y,
    uintptr_t returnAddress,
    uintptr_t movieStripeOutRet,
    const DesignSpace& ds
);

// Computes corrected slide-animation starting position for UIObject::StartSlideAnim modes
// that hardcode 800/600 in retail (mode 1: from right, mode 3: from bottom, mode 5: out bottom),
// using the parent container's actual dimensions instead of stock 800x600.
// Returns false when mode is unaffected or container dimensions match stock 800x600.
bool ComputeSlideAnimStartPos(
    uint32_t mode,
    float targetX,
    float targetY,
    float objWidth,
    float objHeight,
    float containerW,
    float containerH,
    UiVec2& outStart
);

// Rebases an active UIObject::StartSlideAnim (modes 1/3/5) onto its parent container's
// dimensions (dw x dh in Mission, 800x600 in centered 4:3 screens) immediately after
// original StartSlideAnim runs, updating start pos via virtual SetPos and recalculating velX/velY.
bool RebaseSlideAnimToParentBounds(
    void* obj,
    uint32_t mode,
    uint32_t durationMs,
    int32_t remainingBefore
);

// Installs Slice 3B Parts 1 & 2 hooks (4:3 menu centering, root clipping expansion, Mission overlays,
// DragLayer sizing, and Bunker drag-and-drop offset correction) when cfg.widescreenHud is true.
bool InstallWidescreenUiPatch(const Config& cfg);

// Removes all Slice 3B Parts 1 & 2 hooks and clears cached target addresses.
void UninstallWidescreenUiPatch();

} // namespace bw
