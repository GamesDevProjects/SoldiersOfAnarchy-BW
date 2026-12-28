#include "hook/patch_widescreen_core.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_memory.h"

#include <MinHook.h>
#include <intrin.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

#pragma intrinsic(_ReturnAddress)

namespace bw {

namespace {

// x87 [disp32] 2-byte opcode prefixes observed across all 145 whitelisted sites.
constexpr uint8_t kOpD8 = 0xD8u;
constexpr uint8_t kOpD9 = 0xD9u;
constexpr uint8_t kModFmul = 0x0Du;  // D8 0D: fmul dword ptr [disp32]
constexpr uint8_t kModFcomp = 0x1Du; // D8 1D: fcomp dword ptr [disp32]
constexpr uint8_t kModFsub = 0x25u;  // D8 25: fsub dword ptr [disp32]
constexpr uint8_t kModFsubr = 0x2Du; // D8 2D: fsubr dword ptr [disp32]
constexpr uint8_t kModFdivr = 0x3Du; // D8 3D: fdivr dword ptr [disp32]
constexpr uint8_t kModFld = 0x05u;   // D9 05: fld dword ptr [disp32]

using InitializeFontsFn = HRESULT(__thiscall*)(void* app, void* fontManager);
using EventDispatcherFn = HRESULT(__thiscall*)(void* self, uint32_t eventType, void* eventData);
using BinkPlayerRenderFn = HRESULT(__thiscall*)(void* self);
using CreateFontAFn = HFONT(WINAPI*)(
    int cHeight,
    int cWidth,
    int cEscapement,
    int cOrientation,
    int cWeight,
    DWORD bItalic,
    DWORD bUnderline,
    DWORD bStrikeOut,
    DWORD iCharSet,
    DWORD iOutPrecision,
    DWORD iClipPrecision,
    DWORD iQuality,
    DWORD iPitchAndFamily,
    LPCSTR pszFaceName
);

// ---------------------------------------------------------------------------
// Whitelisted Slice 3A x87 disp32 operand tables (145 sites total, RU & EN)
// Strictly excludes 0x6418EF (uses 1/800 with physical height [eax+0xEC]).
// ---------------------------------------------------------------------------

constexpr std::array<X87OperandSite, 6> kSetCursorAxisSites{{
    {0x0096u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x00BDu, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x00D6u, kOpD8, kModFmul, DesignSpaceField::H},
    {0x0143u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0168u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x0181u, kOpD8, kModFmul, DesignSpaceField::W},
}};

constexpr std::array<X87OperandSite, 8> kUiRectTransformSites{{
    {0x0032u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x007Cu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x012Eu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0174u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0057u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x00A1u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x015Du, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x018Fu, kOpD8, kModFmul, DesignSpaceField::InvH},
}};

constexpr std::array<X87OperandSite, 4> kDxuiCursorsSites{{
    {0x014Au, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x015Bu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0174u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x0189u, kOpD8, kModFmul, DesignSpaceField::InvH},
}};

constexpr std::array<X87OperandSite, 2> kUiCaptionSites{{
    {0x0489u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0493u, kOpD8, kModFmul, DesignSpaceField::InvH},
}};

constexpr std::array<X87OperandSite, 2> kUiControlSites{{
    {0x0354u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x035Eu, kOpD8, kModFmul, DesignSpaceField::InvH},
}};

constexpr std::array<X87OperandSite, 2> kUiPanelSites{{
    {0x01D0u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x01DDu, kOpD8, kModFmul, DesignSpaceField::InvH},
}};

constexpr std::array<X87OperandSite, 2> kBinkPlayerSites{{
    {0x05DBu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x05E8u, kOpD8, kModFmul, DesignSpaceField::InvH},
}};

constexpr std::array<X87OperandSite, 10> kSelectorUiSites{{
    {0x0038u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0092u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x00FEu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0181u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x01FAu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0073u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x00D2u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x014Cu, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x01D6u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x024Cu, kOpD8, kModFmul, DesignSpaceField::InvH},
}};

constexpr std::array<X87OperandSite, 6> kMinimapASites{{
    {0x00E3u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0101u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0193u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x00ADu, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x00CBu, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x01BCu, kOpD8, kModFmul, DesignSpaceField::InvH},
}};

constexpr std::array<X87OperandSite, 2> kMinimapBSites{{
    {0x014Eu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x01C8u, kOpD8, kModFmul, DesignSpaceField::InvW},
}};

constexpr std::array<X87OperandSite, 24> kMinimapCSites{{
    {0x0037u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x00A4u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0112u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x017Eu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x01EFu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0259u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x02D6u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x035Au, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x03DEu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0458u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x04D2u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x054Fu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0068u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x00D6u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x013Cu, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x01A8u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x0221u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x028Fu, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x030Fu, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x038Fu, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x0413u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x048Du, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x0507u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x0584u, kOpD8, kModFmul, DesignSpaceField::InvH},
}};

constexpr std::array<X87OperandSite, 4> kMinimapDSites{{
    {0x0210u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0270u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x023Au, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x02B1u, kOpD8, kModFmul, DesignSpaceField::InvH},
}};

constexpr std::array<X87OperandSite, 8> kMinimapESites{{
    {0x00B2u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x013Fu, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x01B0u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x0221u, kOpD8, kModFmul, DesignSpaceField::InvW},
    {0x00E5u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x0170u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x01E9u, kOpD8, kModFmul, DesignSpaceField::InvH},
    {0x0259u, kOpD8, kModFmul, DesignSpaceField::InvH},
}};

constexpr std::array<X87OperandSite, 38> kCamEventSites{{
    {0x0732u, kOpD8, kModFcomp, DesignSpaceField::MaxX},
    {0x0A76u, kOpD8, kModFcomp, DesignSpaceField::MaxX},
    {0x0FCDu, kOpD8, kModFcomp, DesignSpaceField::MaxX},
    {0x1061u, kOpD8, kModFcomp, DesignSpaceField::MaxX},
    {0x12A1u, kOpD8, kModFcomp, DesignSpaceField::MaxX},
    {0x0758u, kOpD8, kModFcomp, DesignSpaceField::MaxY},
    {0x0887u, kOpD8, kModFcomp, DesignSpaceField::MaxY},
    {0x0FF3u, kOpD8, kModFcomp, DesignSpaceField::MaxY},
    {0x103Fu, kOpD8, kModFcomp, DesignSpaceField::MaxY},
    {0x1189u, kOpD8, kModFcomp, DesignSpaceField::MaxY},
    {0x04ABu, kOpD8, kModFcomp, DesignSpaceField::EdgeX},
    {0x04D3u, kOpD8, kModFcomp, DesignSpaceField::EdgeY},
    {0x07A0u, kOpD8, kModFcomp, DesignSpaceField::HalfW},
    {0x089Cu, kOpD8, kModFcomp, DesignSpaceField::HalfW},
    {0x10A8u, kOpD8, kModFcomp, DesignSpaceField::HalfW},
    {0x119Eu, kOpD8, kModFcomp, DesignSpaceField::HalfW},
    {0x0994u, kOpD8, kModFcomp, DesignSpaceField::HalfH},
    {0x0A8Bu, kOpD8, kModFcomp, DesignSpaceField::HalfH},
    {0x1289u, kOpD8, kModFcomp, DesignSpaceField::HalfH},
    {0x12B2u, kOpD8, kModFcomp, DesignSpaceField::HalfH},
    {0x081Au, kOpD8, kModFsub, DesignSpaceField::ThreeQuarterW},
    {0x0916u, kOpD8, kModFsub, DesignSpaceField::ThreeQuarterW},
    {0x1120u, kOpD8, kModFsub, DesignSpaceField::ThreeQuarterW},
    {0x1216u, kOpD8, kModFsub, DesignSpaceField::ThreeQuarterW},
    {0x0A09u, kOpD8, kModFsub, DesignSpaceField::ThreeQuarterH},
    {0x0B00u, kOpD8, kModFsub, DesignSpaceField::ThreeQuarterH},
    {0x07B1u, kOpD8, kModFmul, DesignSpaceField::InvQuarterW},
    {0x0820u, kOpD8, kModFmul, DesignSpaceField::InvQuarterW},
    {0x08ADu, kOpD8, kModFmul, DesignSpaceField::InvQuarterW},
    {0x091Cu, kOpD8, kModFmul, DesignSpaceField::InvQuarterW},
    {0x10B9u, kOpD8, kModFmul, DesignSpaceField::InvQuarterW},
    {0x1126u, kOpD8, kModFmul, DesignSpaceField::InvQuarterW},
    {0x11AFu, kOpD8, kModFmul, DesignSpaceField::InvQuarterW},
    {0x121Cu, kOpD8, kModFmul, DesignSpaceField::InvQuarterW},
    {0x09A5u, kOpD8, kModFmul, DesignSpaceField::InvQuarterH},
    {0x0A0Fu, kOpD8, kModFmul, DesignSpaceField::InvQuarterH},
    {0x0A9Cu, kOpD8, kModFmul, DesignSpaceField::InvQuarterH},
    {0x0B06u, kOpD8, kModFmul, DesignSpaceField::InvQuarterH},
}};

constexpr std::array<X87OperandSite, 3> kUiPopupClampSites{{
    {0x001Cu, kOpD8, kModFcomp, DesignSpaceField::W},
    {0x0029u, kOpD9, kModFld, DesignSpaceField::W},
    {0x0059u, kOpD8, kModFcomp, DesignSpaceField::H},
}};

constexpr std::array<X87OperandSite, 4> kPickR1R2R4Sites{{
    {0x030Au, kOpD8, kModFsub, DesignSpaceField::HalfW},
    {0x0310u, kOpD8, kModFmul, DesignSpaceField::InvHalfW},
    {0x031Au, kOpD9, kModFld, DesignSpaceField::HalfH},
    {0x0327u, kOpD8, kModFmul, DesignSpaceField::InvHalfH},
}};

constexpr std::array<X87OperandSite, 4> kPickR3Sites{{
    {0x032Bu, kOpD8, kModFsub, DesignSpaceField::HalfW},
    {0x0331u, kOpD8, kModFmul, DesignSpaceField::InvHalfW},
    {0x033Bu, kOpD9, kModFld, DesignSpaceField::HalfH},
    {0x0348u, kOpD8, kModFmul, DesignSpaceField::InvHalfH},
}};

constexpr std::array<X87OperandSite, 2> kSelectionBoxHitSites{{
    {0x00F8u, kOpD8, kModFmul, DesignSpaceField::HalfW},
    {0x0108u, kOpD8, kModFmul, DesignSpaceField::HalfH},
}};

constexpr std::array<X87OperandSite, 4> kObjectUiProjectSites{{
    {0x00F8u, kOpD8, kModFmul, DesignSpaceField::HalfW},
    {0x010Cu, kOpD8, kModFmul, DesignSpaceField::HalfH},
    {0x012Bu, kOpD8, kModFcomp, DesignSpaceField::W},
    {0x014Du, kOpD8, kModFcomp, DesignSpaceField::H},
}};

constexpr std::array<X87OperandSite, 2> kInitializeFontsScaleSites{{
    {0x0050u, kOpD8, kModFdivr, DesignSpaceField::H},
    {0x0060u, kOpD8, kModFdivr, DesignSpaceField::W},
}};

constexpr std::array<X87OperandSite, 1> kMovieStripeInBottomSites{{
    {0x0017u, kOpD8, kModFsubr, DesignSpaceField::H},
}};

constexpr std::array<WidescreenX87Group, 23> kAllX87Groups{{
    {"SET_CURSOR_AXIS", &sig::kSetCursorAxis, 0, kSetCursorAxisSites.data(), kSetCursorAxisSites.size()},
    {"UI_RECT_TRANSFORM", &sig::kUiRectTransform, 0, kUiRectTransformSites.data(), kUiRectTransformSites.size()},
    {"DXUI_CURSORS", &sig::kDxuiCursors, 0, kDxuiCursorsSites.data(), kDxuiCursorsSites.size()},
    {"UI_CAPTION", &sig::kUiCaption, 0, kUiCaptionSites.data(), kUiCaptionSites.size()},
    {"UI_CONTROL", &sig::kUiControl, 0, kUiControlSites.data(), kUiControlSites.size()},
    {"UI_PANEL", &sig::kUiPanel, 0, kUiPanelSites.data(), kUiPanelSites.size()},
    {"BINK_PLAYER", &sig::kBinkPlayer, 0, kBinkPlayerSites.data(), kBinkPlayerSites.size()},
    {"SELECTOR_UI", &sig::kSelectorUi, 0, kSelectorUiSites.data(), kSelectorUiSites.size()},
    {"MINIMAP_A", &sig::kMinimapA, 0, kMinimapASites.data(), kMinimapASites.size()},
    {"MINIMAP_B", &sig::kMinimapB, 0, kMinimapBSites.data(), kMinimapBSites.size()},
    {"MINIMAP_C", &sig::kMinimapC, 0, kMinimapCSites.data(), kMinimapCSites.size()},
    {"MINIMAP_D", &sig::kMinimapD, 0, kMinimapDSites.data(), kMinimapDSites.size()},
    {"MINIMAP_E", &sig::kMinimapE, 0, kMinimapESites.data(), kMinimapESites.size()},
    {"CAM_EVENT", &sig::kCamEvent, 0, kCamEventSites.data(), kCamEventSites.size()},
    {"UI_POPUP_CLAMP", &sig::kUiPopupClamp, 0, kUiPopupClampSites.data(), kUiPopupClampSites.size()},
    {"PICK_R1", &sig::kPickR1Anchor, sig::kPickR1EntryDelta, kPickR1R2R4Sites.data(), kPickR1R2R4Sites.size()},
    {"PICK_R2", &sig::kPickR2Anchor, sig::kPickR2EntryDelta, kPickR1R2R4Sites.data(), kPickR1R2R4Sites.size()},
    {"PICK_R3", &sig::kPickR3Anchor, sig::kPickR3EntryDelta, kPickR3Sites.data(), kPickR3Sites.size()},
    {"PICK_R4", &sig::kPickR4Anchor, sig::kPickR4EntryDelta, kPickR1R2R4Sites.data(), kPickR1R2R4Sites.size()},
    {"SELECTION_BOX_HIT", &sig::kSelectionBoxHit, 0, kSelectionBoxHitSites.data(), kSelectionBoxHitSites.size()},
    {"OBJECT_UI_PROJECT", &sig::kObjectUiProject, 0, kObjectUiProjectSites.data(), kObjectUiProjectSites.size()},
    {"INITIALIZE_FONTS", &sig::kInitializeFonts, 0, kInitializeFontsScaleSites.data(), kInitializeFontsScaleSites.size()},
    {"MOVIE_STRIPE_IN_BOTTOM", &sig::kMovieStripeInBottom, 0, kMovieStripeInBottomSites.data(), kMovieStripeInBottomSites.size()},
}};

// ---------------------------------------------------------------------------
// Process-stable runtime state
// ---------------------------------------------------------------------------

DesignSpace g_designSpace{};
X87Disp32Patcher g_x87Patcher{};

std::atomic<bool> g_installed{false};
std::atomic<HudScale> g_hudScale{HudScale::Large};
std::atomic<VideoScaling> g_videoScaling{VideoScaling::Fit};
std::atomic<uint32_t> g_physicalW{0};
std::atomic<uint32_t> g_physicalH{0};

std::atomic<uintptr_t> g_initializeFontsAddr{0};
std::array<uintptr_t, 4> g_handleMessageRetAddrs{0, 0, 0, 0};

void* g_initFontsTarget = nullptr;
void* g_eventDispatcherTarget = nullptr;
void* g_binkPlayerTarget = nullptr;
std::atomic<InitializeFontsFn> g_origInitializeFonts{nullptr};
std::atomic<EventDispatcherFn> g_origEventDispatcher{nullptr};
std::atomic<BinkPlayerRenderFn> g_origBinkPlayerRender{nullptr};

uintptr_t g_createFontMovDispAddr = 0;
std::atomic<uint32_t> g_origCreateFontIatSlotVa{0};

uintptr_t g_renderClearFlagsAddr = 0;
bool g_renderClearPatched = false;

std::atomic<bool> g_fontGlyphFixInstalled{false};
uintptr_t g_fontGlyphFixAddr = 0;
std::array<uint8_t, kFontGlyphXOriginPatchSize> g_fontGlyphFixOrigBytes{};

template <typename T>
T ReadField(const void* base, size_t offset) {
    T val{};
    std::memcpy(&val, static_cast<const uint8_t*>(base) + offset, sizeof(T));
    return val;
}

template <typename T>
void WriteField(void* base, size_t offset, const T& val) {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &val, sizeof(T));
}

bool IsValidRenderDimension(int32_t dim) {
    return dim > 0 && static_cast<uint32_t>(dim) <= kMaxValidPhysicalDim;
}

CreateFontAFn ResolveOriginalCreateFontA() {
    const uint32_t iatSlotVa = g_origCreateFontIatSlotVa.load(std::memory_order_acquire);
    if (iatSlotVa != 0) {
        CreateFontAFn orig = nullptr;
        std::memcpy(&orig, reinterpret_cast<const void*>(static_cast<uintptr_t>(iatSlotVa)), sizeof(orig));
        if (orig) {
            return orig;
        }
    }
    HMODULE gdi32 = GetModuleHandleW(L"gdi32.dll");
    if (!gdi32) {
        return nullptr;
    }
    return reinterpret_cast<CreateFontAFn>(GetProcAddress(gdi32, "CreateFontA"));
}

HFONT WINAPI HookedCreateFontA(
    int cHeight,
    int cWidth,
    int cEscapement,
    int cOrientation,
    int cWeight,
    DWORD bItalic,
    DWORD bUnderline,
    DWORD bStrikeOut,
    DWORD iCharSet,
    DWORD iOutPrecision,
    DWORD iClipPrecision,
    DWORD iQuality,
    DWORD iPitchAndFamily,
    LPCSTR pszFaceName
) {
    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const int scaledHeight = ScaleCreateFontHeight(
        retAddr,
        g_initializeFontsAddr.load(std::memory_order_acquire),
        cHeight,
        g_physicalW.load(std::memory_order_acquire),
        g_physicalH.load(std::memory_order_acquire),
        g_designSpace
    );

    CreateFontAFn orig = ResolveOriginalCreateFontA();
    if (!orig) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return nullptr;
    }

    // Preserve every other parameter verbatim (including iCharSet for Cyrillic).
    return orig(
        scaledHeight,
        cWidth,
        cEscapement,
        cOrientation,
        cWeight,
        bItalic,
        bUnderline,
        bStrikeOut,
        iCharSet,
        iOutPrecision,
        iClipPrecision,
        iQuality,
        iPitchAndFamily,
        pszFaceName
    );
}

// Process-stable indirect function pointer referenced by redirected "mov edi, [disp32]".
CreateFontAFn g_createFontProxyPtr = &HookedCreateFontA;

HRESULT __fastcall HookedInitializeFonts(void* app, void* /*edx*/, void* fontManager) {
    void* displayDevice = nullptr;
    EffectiveRenderResolution resolved{};

    if (app) {
        const bool isExclusive = ReadField<uint8_t>(app, kAppFullscreenFlagOffset) != 0u;
        const int32_t clientW = ReadField<int32_t>(app, kAppClientWidthOffset);
        const int32_t clientH = ReadField<int32_t>(app, kAppClientHeightOffset);
        displayDevice = ReadField<void*>(app, kAppDisplayDeviceOffset);
        int32_t deviceW = 0;
        int32_t deviceH = 0;
        if (displayDevice) {
            deviceW = ReadField<int32_t>(displayDevice, kDisplayWidthOffset);
            deviceH = ReadField<int32_t>(displayDevice, kDisplayHeightOffset);
        }

        resolved = ResolveEffectiveRenderResolution(isExclusive, clientW, clientH, deviceW, deviceH);
        if (resolved.valid) {
            const HudScale scale = g_hudScale.load(std::memory_order_acquire);
            g_physicalW.store(resolved.width, std::memory_order_release);
            g_physicalH.store(resolved.height, std::memory_order_release);
            UpdateDesignSpace(g_designSpace, resolved.width, resolved.height, scale, true);

            BW_LOG_INFO(
                "WidescreenCore: InitializeFonts mode=%s physical=%ux%u (device=%dx%d, client=%dx%d, deviceSync=%d) -> DesignSpace=%.0fx%.0f (HudScale=%s).",
                isExclusive ? "exclusive" : "non-exclusive",
                static_cast<unsigned>(resolved.width),
                static_cast<unsigned>(resolved.height),
                static_cast<int>(deviceW),
                static_cast<int>(deviceH),
                static_cast<int>(clientW),
                static_cast<int>(clientH),
                (displayDevice && resolved.overrideDisplayDevice) ? 1 : 0,
                static_cast<double>(g_designSpace.w),
                static_cast<double>(g_designSpace.h),
                HudScaleName(scale)
            );
        }
    }

    InitializeFontsFn orig = g_origInitializeFonts.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    ScopedDisplayDeviceSizeGuard deviceGuard(
        displayDevice,
        resolved.valid && resolved.overrideDisplayDevice,
        static_cast<int32_t>(resolved.width),
        static_cast<int32_t>(resolved.height)
    );
    return orig(app, fontManager);
}

HRESULT __fastcall HookedEventDispatcher(void* self, void* /*edx*/, uint32_t eventType, void* eventData) {
    EventDispatcherFn orig = g_origEventDispatcher.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    AxisEvent localAxis{};
    ButtonEvent localButton{};
    void* const payload = PrepareEventDispatcherPayload(
        eventType,
        eventData,
        retAddr,
        g_handleMessageRetAddrs,
        g_designSpace,
        localAxis,
        localButton
    );
    return orig(self, eventType, payload);
}

HRESULT __fastcall HookedBinkPlayerRender(void* self, void* /*edx*/) {
    BinkPlayerRenderFn orig = g_origBinkPlayerRender.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    if (self && ReadField<uint8_t>(self, kBinkPlayerFullscreenOffset) != 0u) {
        void* const hbink = ReadField<void*>(self, kBinkPlayerHandleOffset);
        if (hbink) {
            uint32_t videoW = ReadField<uint32_t>(hbink, 0u);
            uint32_t videoH = ReadField<uint32_t>(hbink, 4u);
            if (videoW < 16u || videoW > 8192u || videoH < 16u || videoH > 8192u) {
                videoW = 640u;
                videoH = 480u;
            }
            const uint32_t physW = g_physicalW.load(std::memory_order_acquire);
            const uint32_t physH = g_physicalH.load(std::memory_order_acquire);
            const BinkVideoRectF rect = ComputeFullscreenBinkRect(
                g_videoScaling.load(std::memory_order_acquire),
                videoW,
                videoH,
                physW,
                physH,
                g_designSpace
            );
            WriteField(self, kBinkPlayerRectOffset, rect);
        }
    }

    return orig(self);
}

} // namespace

std::span<const WidescreenX87Group> GetWidescreenX87Groups() {
    return std::span<const WidescreenX87Group>(kAllX87Groups.data(), kAllX87Groups.size());
}

bool IsHandleMessageDispatchReturn(
    uintptr_t returnAddress,
    const std::array<uintptr_t, 4>& allowedReturns
) {
    if (returnAddress == 0) {
        return false;
    }
    for (uintptr_t allowed : allowedReturns) {
        if (allowed != 0 && returnAddress == allowed) {
            return true;
        }
    }
    return false;
}

bool RescaleAxisEvent(AxisEvent& ev, float designW, float designH) {
    if (ev.axis == kMouseAxisX) {
        ev.value *= (designW / kStockDesignWidth);
        return true;
    }
    if (ev.axis == kMouseAxisY) {
        ev.value *= (designH / kStockDesignHeight);
        return true;
    }
    return false;
}

void RescaleButtonEvent(ButtonEvent& ev, float designW, float designH) {
    ev.x *= (designW / kStockDesignWidth);
    ev.y *= (designH / kStockDesignHeight);
}

void* PrepareEventDispatcherPayload(
    uint32_t eventType,
    void* eventData,
    uintptr_t returnAddress,
    const std::array<uintptr_t, 4>& allowedReturns,
    const DesignSpace& ds,
    AxisEvent& localAxisOut,
    ButtonEvent& localButtonOut
) {
    if (!eventData || !IsHandleMessageDispatchReturn(returnAddress, allowedReturns)) {
        return eventData;
    }
    if (ds.w == kStockDesignWidth && ds.h == kStockDesignHeight) {
        return eventData;
    }

    if (eventType == kEventTypeMouseAxis) {
        std::memcpy(&localAxisOut, eventData, sizeof(AxisEvent));
        if (RescaleAxisEvent(localAxisOut, ds.w, ds.h)) {
            return &localAxisOut;
        }
        return eventData;
    }

    if (eventType >= kEventTypeMouseButtonMin && eventType <= kEventTypeMouseButtonMax) {
        std::memcpy(&localButtonOut, eventData, sizeof(ButtonEvent));
        RescaleButtonEvent(localButtonOut, ds.w, ds.h);
        return &localButtonOut;
    }

    return eventData;
}

EffectiveRenderResolution ResolveEffectiveRenderResolution(
    bool isExclusiveFullscreen,
    int32_t clientW,
    int32_t clientH,
    int32_t displayDeviceW,
    int32_t displayDeviceH
) {
    if (!isExclusiveFullscreen && IsValidRenderDimension(clientW) && IsValidRenderDimension(clientH)) {
        return EffectiveRenderResolution{
            static_cast<uint32_t>(clientW),
            static_cast<uint32_t>(clientH),
            true,
            (displayDeviceW != clientW || displayDeviceH != clientH),
        };
    }

    if (IsValidRenderDimension(displayDeviceW) && IsValidRenderDimension(displayDeviceH)) {
        return EffectiveRenderResolution{
            static_cast<uint32_t>(displayDeviceW),
            static_cast<uint32_t>(displayDeviceH),
            true,
            false,
        };
    }

    return EffectiveRenderResolution{};
}

ScopedDisplayDeviceSizeGuard::ScopedDisplayDeviceSizeGuard(
    void* displayDevice,
    bool apply,
    int32_t width,
    int32_t height
)
    : displayDevice_(displayDevice) {
    if (!displayDevice_ || !apply || !IsValidRenderDimension(width) || !IsValidRenderDimension(height)) {
        return;
    }

    origWidth_ = ReadField<int32_t>(displayDevice_, kDisplayWidthOffset);
    origHeight_ = ReadField<int32_t>(displayDevice_, kDisplayHeightOffset);
    WriteField<int32_t>(displayDevice_, kDisplayWidthOffset, width);
    WriteField<int32_t>(displayDevice_, kDisplayHeightOffset, height);
    active_ = true;
}

ScopedDisplayDeviceSizeGuard::~ScopedDisplayDeviceSizeGuard() {
    if (!active_ || !displayDevice_) {
        return;
    }
    WriteField<int32_t>(displayDevice_, kDisplayWidthOffset, origWidth_);
    WriteField<int32_t>(displayDevice_, kDisplayHeightOffset, origHeight_);
    active_ = false;
}

int ScaleCreateFontHeight(
    uintptr_t returnAddress,
    uintptr_t initializeFontsAddr,
    int originalHeight,
    uint32_t physicalW,
    uint32_t physicalH,
    const DesignSpace& ds
) {
    if (initializeFontsAddr == 0 || returnAddress < initializeFontsAddr) {
        return originalHeight;
    }
    if (physicalW == 0 || physicalH == 0 ||
        !std::isfinite(ds.w) || !std::isfinite(ds.h) ||
        ds.w <= 0.0f || ds.h <= 0.0f) {
        return originalHeight;
    }

    const uintptr_t relOffset = returnAddress - initializeFontsAddr;
    for (const TahomaFontSite& site : kTahomaFontSites) {
        if (site.returnOffset == relOffset) {
            const double scaleX = static_cast<double>(physicalW) / static_cast<double>(ds.w);
            const double scaleY = static_cast<double>(physicalH) / static_cast<double>(ds.h);
            const double scale = std::min(scaleX, scaleY);
            if (!std::isfinite(scale) || scale <= 0.0) {
                return originalHeight;
            }
            int mag = static_cast<int>(std::floor(static_cast<double>(site.baseHeight) * scale));
            if (mag < 1) {
                mag = 1;
            }
            return (originalHeight < 0) ? -mag : mag;
        }
    }
    return originalHeight;
}

std::optional<uint32_t> VerifyCreateFontMovSite(const uint8_t* movBytes, size_t availableBytes) {
    if (!movBytes || availableBytes < 6) {
        return std::nullopt;
    }
    if (movBytes[0] != 0x8Bu || movBytes[1] != 0x3Du) {
        return std::nullopt;
    }
    uint32_t iatSlotVa = 0;
    std::memcpy(&iatSlotVa, movBytes + 2, sizeof(iatSlotVa));
    if (iatSlotVa == 0) {
        return std::nullopt;
    }
    return iatSlotVa;
}

bool BuildFontGlyphXOriginPatch(
    const uint8_t* origBytes,
    size_t availableBytes,
    std::array<uint8_t, kFontGlyphXOriginPatchSize>& outPatched
) {
    if (!origBytes || availableBytes < kFontGlyphXOriginPatchSize) {
        return false;
    }

    // Expected stock 31-byte sequence at CDXFont::FormatLine + 0x2F5 (0x00631ED5):
    //   00: DB 43 10                   fild dword ptr [ebx + 0x10]
    //   03: 83 EC 08                   sub esp, 8
    //   06: D8 84 24 88 00 00 00       fadd dword ptr [esp + 0x88]
    //   0D: D8 76 74                   fdiv dword ptr [esi + 0x74]
    //   10: DD 1C 24                   fstp qword ptr [esp]
    //   13: E8 <rel32>                 call floor
    //   18: D8 4E 74                   fmul dword ptr [esi + 0x74]
    //   1B: D9 5C 24 38                fstp dword ptr [esp + 0x38]
    static constexpr uint8_t kPrefix[20] = {
        0xDBu, 0x43u, 0x10u,
        0x83u, 0xECu, 0x08u,
        0xD8u, 0x84u, 0x24u, 0x88u, 0x00u, 0x00u, 0x00u,
        0xD8u, 0x76u, 0x74u,
        0xDDu, 0x1Cu, 0x24u,
        0xE8u,
    };
    static constexpr uint8_t kSuffix[7] = {
        0xD8u, 0x4Eu, 0x74u,
        0xD9u, 0x5Cu, 0x24u, 0x38u,
    };

    if (std::memcmp(origBytes, kPrefix, sizeof(kPrefix)) != 0 ||
        std::memcmp(origBytes + 24u, kSuffix, sizeof(kSuffix)) != 0) {
        return false;
    }

    int32_t origRel32 = 0;
    std::memcpy(&origRel32, origBytes + 20u, sizeof(origRel32));
    const int64_t newRel32Signed = static_cast<int64_t>(origRel32) + 3;
    if (newRel32Signed < static_cast<int64_t>(INT32_MIN) ||
        newRel32Signed > static_cast<int64_t>(INT32_MAX)) {
        return false;
    }
    const int32_t newRel32 = static_cast<int32_t>(newRel32Signed);

    // Patched 31-byte sequence:
    //   00: 83 EC 08                   sub esp, 8
    //   03: D9 84 24 88 00 00 00       fld dword ptr [esp + 0x88]
    //   0A: D8 76 74                   fdiv dword ptr [esi + 0x74]
    //   0D: DD 1C 24                   fstp qword ptr [esp]
    //   10: E8 <rel32 + 3>             call floor
    //   15: DA 43 10                   fiadd dword ptr [ebx + 0x10]
    //   18: D8 4E 74                   fmul dword ptr [esi + 0x74]
    //   1B: D9 5C 24 38                fstp dword ptr [esp + 0x38]
    static constexpr uint8_t kPatchedHead[17] = {
        0x83u, 0xECu, 0x08u,
        0xD9u, 0x84u, 0x24u, 0x88u, 0x00u, 0x00u, 0x00u,
        0xD8u, 0x76u, 0x74u,
        0xDDu, 0x1Cu, 0x24u,
        0xE8u,
    };
    static constexpr uint8_t kPatchedTail[10] = {
        0xDAu, 0x43u, 0x10u,
        0xD8u, 0x4Eu, 0x74u,
        0xD9u, 0x5Cu, 0x24u, 0x38u,
    };

    std::memcpy(outPatched.data(), kPatchedHead, sizeof(kPatchedHead));
    std::memcpy(outPatched.data() + 17u, &newRel32, sizeof(newRel32));
    std::memcpy(outPatched.data() + 21u, kPatchedTail, sizeof(kPatchedTail));
    return true;
}

bool InstallFontGlyphSpacingFix() {
    bool expected = false;
    if (!g_fontGlyphFixInstalled.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto siteAddr = ScanModuleSectionUnique(
        exeBase, sig::kFontGlyphXOrigin.section, sig::kFontGlyphXOrigin.pattern);
    if (!siteAddr) {
        BW_LOG_WARN("FontSpacingFix: failed to resolve FONT_GLYPH_X_ORIGIN signature.");
        g_fontGlyphFixInstalled.store(false, std::memory_order_release);
        return false;
    }

    const auto* origPtr = reinterpret_cast<const uint8_t*>(*siteAddr);
    std::array<uint8_t, kFontGlyphXOriginPatchSize> origCopy{};
    std::memcpy(origCopy.data(), origPtr, origCopy.size());

    std::array<uint8_t, kFontGlyphXOriginPatchSize> patchedBytes{};
    if (!BuildFontGlyphXOriginPatch(origCopy.data(), origCopy.size(), patchedBytes)) {
        BW_LOG_WARN(
            "FontSpacingFix: byte verification failed at 0x%08X.",
            static_cast<unsigned>(*siteAddr)
        );
        g_fontGlyphFixInstalled.store(false, std::memory_order_release);
        return false;
    }

    if (!WriteMemory(*siteAddr, patchedBytes.data(), patchedBytes.size())) {
        BW_LOG_ERROR(
            "FontSpacingFix: WriteMemory failed at 0x%08X.",
            static_cast<unsigned>(*siteAddr)
        );
        g_fontGlyphFixInstalled.store(false, std::memory_order_release);
        return false;
    }

    g_fontGlyphFixOrigBytes = origCopy;
    g_fontGlyphFixAddr = *siteAddr;
    BW_LOG_INFO(
        "FontSpacingFix: active at 0x%08X (fixed gmptGlyphOrigin.x unit mismatch in CDXFont::FormatLine).",
        static_cast<unsigned>(*siteAddr)
    );
    return true;
}

void UninstallFontGlyphSpacingFix() {
    if (!g_fontGlyphFixInstalled.exchange(false)) {
        return;
    }
    if (g_fontGlyphFixAddr != 0) {
        WriteMemory(g_fontGlyphFixAddr, g_fontGlyphFixOrigBytes.data(), g_fontGlyphFixOrigBytes.size());
        g_fontGlyphFixAddr = 0;
    }
}

bool VerifyRenderClearPushSite(const uint8_t* pushBytes, size_t availableBytes) {
    if (!pushBytes || availableBytes < 2) {
        return false;
    }
    return pushBytes[0] == 0x6Au && pushBytes[1] == kStockRenderClearFlags;
}

BinkVideoRectF ComputeFullscreenBinkRect(
    VideoScaling scaling,
    uint32_t videoW,
    uint32_t videoH,
    uint32_t physicalW,
    uint32_t physicalH,
    const DesignSpace& ds
) {
    if (!std::isfinite(ds.w) || !std::isfinite(ds.h) || ds.w <= 0.0f || ds.h <= 0.0f) {
        return BinkVideoRectF{0.0f, 0.0f, kStockDesignWidth, kStockDesignHeight};
    }

    const float vidW = (videoW > 0u) ? static_cast<float>(videoW) : 640.0f;
    const float vidH = (videoH > 0u) ? static_cast<float>(videoH) : 480.0f;

    const float physW = (physicalW > 0u) ? static_cast<float>(physicalW) : ds.w;
    const float physH = (physicalH > 0u) ? static_cast<float>(physicalH) : ds.h;

    const float fitScale = std::min(physW / vidW, physH / vidH);
    const float scale = (scaling == VideoScaling::Center)
        ? std::min(1.0f, fitScale)
        : fitScale;

    const float drawW = vidW * scale;
    const float drawH = vidH * scale;
    const float px0 = (physW - drawW) * 0.5f;
    const float py0 = (physH - drawH) * 0.5f;

    const float pxToDesignX = ds.w / physW;
    const float pxToDesignY = ds.h / physH;
    return BinkVideoRectF{
        px0 * pxToDesignX,
        py0 * pxToDesignY,
        (px0 + drawW) * pxToDesignX,
        (py0 + drawH) * pxToDesignY,
    };
}

const DesignSpace& GetActiveDesignSpace() {
    return g_designSpace;
}

bool InstallWidescreenCorePatch(const Config& cfg) {
    if (!cfg.widescreenHud) {
        ResetDesignSpace(g_designSpace);
        BW_LOG_INFO("WidescreenCore: disabled via soa_bw.ini ([Display] WidescreenHud=0).");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const uintptr_t actualImageBase = reinterpret_cast<uintptr_t>(exeBase);
    const int64_t imageBaseDelta =
        static_cast<int64_t>(actualImageBase) - static_cast<int64_t>(kDefaultGameImageBase);
    const uintptr_t excludedVa =
        static_cast<uintptr_t>(static_cast<int64_t>(kExcludedPhysicalHeightScaleVa) + imageBaseDelta);

    // 1. Resolve all primary function anchors before modifying any bytes.
    const auto handleMessageAddr = ScanModuleSectionUnique(
        exeBase, sig::kMessageHandlerMinimize1.section, sig::kMessageHandlerMinimize1.pattern);
    const auto eventDispatcherAddr = ScanModuleSectionUnique(
        exeBase, sig::kEventDispatcher.section, sig::kEventDispatcher.pattern);
    const auto initFontsAddr = ScanModuleSectionUnique(
        exeBase, sig::kInitializeFonts.section, sig::kInitializeFonts.pattern);
    const auto renderClearAddr = ScanModuleSectionUnique(
        exeBase, sig::kRenderClearCall.section, sig::kRenderClearCall.pattern);
    const auto binkPlayerAddr = ScanModuleSectionUnique(
        exeBase, sig::kBinkPlayer.section, sig::kBinkPlayer.pattern);

    if (!handleMessageAddr || !eventDispatcherAddr || !initFontsAddr || !renderClearAddr || !binkPlayerAddr) {
        BW_LOG_WARN(
            "WidescreenCore: failed to resolve core signatures (HM=%d, ED=%d, FONTS=%d, CLEAR=%d, BINK=%d).",
            handleMessageAddr.has_value() ? 1 : 0,
            eventDispatcherAddr.has_value() ? 1 : 0,
            initFontsAddr.has_value() ? 1 : 0,
            renderClearAddr.has_value() ? 1 : 0,
            binkPlayerAddr.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    // 2. Resolve and build the complete 145-site x87 redirection batch.
    std::vector<ResolvedX87Site> resolvedSites;
    resolvedSites.reserve(150);

    for (const WidescreenX87Group& group : GetWidescreenX87Groups()) {
        const auto matchAddr = ScanModuleSectionUnique(
            exeBase, group.signature->section, group.signature->pattern);
        if (!matchAddr) {
            BW_LOG_WARN("WidescreenCore: failed to resolve x87 group signature %s.", group.name);
            g_installed.store(false, std::memory_order_release);
            return false;
        }

        const int64_t entryAddrSigned =
            static_cast<int64_t>(*matchAddr) + static_cast<int64_t>(group.entryDelta);
        if (entryAddrSigned <= 0) {
            BW_LOG_WARN("WidescreenCore: invalid entry address computed for %s.", group.name);
            g_installed.store(false, std::memory_order_release);
            return false;
        }
        const uintptr_t entryAddr = static_cast<uintptr_t>(entryAddrSigned);

        for (size_t i = 0; i < group.siteCount; ++i) {
            const X87OperandSite& s = group.sites[i];
            const uintptr_t instrAddr = entryAddr + static_cast<uintptr_t>(s.offset);
            if (instrAddr == excludedVa) {
                BW_LOG_ERROR(
                    "WidescreenCore: refusing to patch explicitly excluded address 0x%08X.",
                    static_cast<unsigned>(instrAddr)
                );
                g_installed.store(false, std::memory_order_release);
                return false;
            }
            const uint32_t expectedVa = static_cast<uint32_t>(
                static_cast<int64_t>(ExpectedStockRdataVa(s.field)) + imageBaseDelta
            );
            resolvedSites.push_back(ResolvedX87Site{
                instrAddr,
                s.opcode0,
                s.opcode1,
                expectedVa,
                s.field
            });
        }
    }

    // 3. Validate CreateFontA mov edi, [IAT] site and D3DCLEAR_TARGET push site before writing.
    const uintptr_t createFontMovAddr = *initFontsAddr + sig::kInitializeFontsCreateFontMovOffset;
    const auto origCreateFontIatSlot = VerifyCreateFontMovSite(
        reinterpret_cast<const uint8_t*>(createFontMovAddr), 6);
    if (!origCreateFontIatSlot) {
        BW_LOG_WARN(
            "WidescreenCore: InitializeFonts+0x181 did not match expected 'mov edi, [IAT CreateFontA]'."
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const uintptr_t clearPushAddr = *renderClearAddr + sig::kRenderClearPushOpcodeOffset;
    if (!VerifyRenderClearPushSite(reinterpret_cast<const uint8_t*>(clearPushAddr), 2)) {
        BW_LOG_WARN(
            "WidescreenCore: RENDER_CLEAR_CALL+0x11 did not match expected '6A 02' (push D3DCLEAR_ZBUFFER)."
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    // 4. Initialize state (DesignSpace starts at stock 800x600 until InitializeFonts runs).
    ResetDesignSpace(g_designSpace);
    g_hudScale.store(cfg.hudScale, std::memory_order_release);
    g_videoScaling.store(cfg.videoScaling, std::memory_order_release);
    g_physicalW.store(0, std::memory_order_release);
    g_physicalH.store(0, std::memory_order_release);
    g_initializeFontsAddr.store(*initFontsAddr, std::memory_order_release);
    g_origCreateFontIatSlotVa.store(*origCreateFontIatSlot, std::memory_order_release);
    for (size_t i = 0; i < sig::kHandleMessageEventDispatchReturnOffsets.size(); ++i) {
        g_handleMessageRetAddrs[i] = *handleMessageAddr + sig::kHandleMessageEventDispatchReturnOffsets[i];
    }

    // 5. Apply all 145 x87 disp32 operand redirections (atomic validate-all-before-write).
    if (!g_x87Patcher.ApplyBatch(resolvedSites, g_designSpace)) {
        BW_LOG_ERROR("WidescreenCore: failed to validate/apply x87 disp32 operand batch.");
        UninstallWidescreenCorePatch();
        return false;
    }

    // 6. Redirect InitializeFonts + 0x183 (mov edi, [IAT CreateFontA]) to &g_createFontProxyPtr.
    const uintptr_t createFontDispAddr = *initFontsAddr + sig::kInitializeFontsCreateFontDispOffset;
    const uint32_t proxyPtrAddr =
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_createFontProxyPtr));
    if (!WriteMemory(createFontDispAddr, &proxyPtrAddr, sizeof(proxyPtrAddr))) {
        BW_LOG_ERROR("WidescreenCore: failed to redirect InitializeFonts CreateFontA pointer.");
        UninstallWidescreenCorePatch();
        return false;
    }
    g_createFontMovDispAddr = createFontDispAddr;

    // 7. Patch 1-byte D3DCLEAR_TARGET flag at RENDER_CLEAR_CALL + 0x12 (0x02 -> 0x03).
    const uintptr_t clearFlagsAddr = *renderClearAddr + sig::kRenderClearFlagsByteOffset;
    const uint8_t patchedClearFlags = kPatchedRenderClearFlags;
    if (!WriteMemory(clearFlagsAddr, &patchedClearFlags, sizeof(patchedClearFlags))) {
        BW_LOG_ERROR("WidescreenCore: failed to patch D3DCLEAR_TARGET byte.");
        UninstallWidescreenCorePatch();
        return false;
    }
    g_renderClearFlagsAddr = clearFlagsAddr;
    g_renderClearPatched = true;

    // 8. Install MinHook detours on InitializeFonts and EventDispatcher.
    auto installHook = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("WidescreenCore: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("WidescreenCore: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            return false;
        }
        return true;
    };

    if (!installHook(*initFontsAddr, reinterpret_cast<void*>(&HookedInitializeFonts), g_initFontsTarget, g_origInitializeFonts, "InitializeFonts") ||
        !installHook(*eventDispatcherAddr, reinterpret_cast<void*>(&HookedEventDispatcher), g_eventDispatcherTarget, g_origEventDispatcher, "EventDispatcher") ||
        !installHook(*binkPlayerAddr, reinterpret_cast<void*>(&HookedBinkPlayerRender), g_binkPlayerTarget, g_origBinkPlayerRender, "BinkPlayerRender")) {
        UninstallWidescreenCorePatch();
        return false;
    }

    BW_LOG_INFO(
        "WidescreenCore: active (HudScale=%s, VideoScaling=%s, x87Sites=%zu, InitFonts=0x%08X, EventDispatcher=0x%08X, BinkPlayer=0x%08X, ClearByte=0x%08X).",
        HudScaleName(cfg.hudScale),
        VideoScalingName(cfg.videoScaling),
        g_x87Patcher.PatchedCount(),
        static_cast<unsigned>(*initFontsAddr),
        static_cast<unsigned>(*eventDispatcherAddr),
        static_cast<unsigned>(*binkPlayerAddr),
        static_cast<unsigned>(clearFlagsAddr)
    );
    return true;
}

void UninstallWidescreenCorePatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    auto removeHook = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeHook(g_binkPlayerTarget, g_origBinkPlayerRender);
    removeHook(g_eventDispatcherTarget, g_origEventDispatcher);
    removeHook(g_initFontsTarget, g_origInitializeFonts);

    if (g_renderClearPatched && g_renderClearFlagsAddr != 0) {
        const uint8_t stockClearFlags = kStockRenderClearFlags;
        WriteMemory(g_renderClearFlagsAddr, &stockClearFlags, sizeof(stockClearFlags));
    }
    g_renderClearPatched = false;
    g_renderClearFlagsAddr = 0;

    if (g_createFontMovDispAddr != 0) {
        const uint32_t origIatSlot = g_origCreateFontIatSlotVa.load(std::memory_order_acquire);
        if (origIatSlot != 0) {
            WriteMemory(g_createFontMovDispAddr, &origIatSlot, sizeof(origIatSlot));
        }
        g_createFontMovDispAddr = 0;
    }
    g_origCreateFontIatSlotVa.store(0, std::memory_order_release);

    g_x87Patcher.RestoreAll();

    g_initializeFontsAddr.store(0, std::memory_order_release);
    g_handleMessageRetAddrs.fill(0);
    g_physicalW.store(0, std::memory_order_release);
    g_physicalH.store(0, std::memory_order_release);
    ResetDesignSpace(g_designSpace);
}

} // namespace bw
