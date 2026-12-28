#include "hook/patch_widescreen_ui.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/patch_widescreen_core.h"

#include <MinHook.h>
#include <intrin.h>
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstring>

#pragma intrinsic(_ReturnAddress)

namespace bw {

namespace {

using ContainerInitFn = void(__thiscall*)(void* root);
using ContainerRenderFn = HRESULT(__thiscall*)(void* root, UiRectF* clip);
using UiSetPosFn = void(__thiscall*)(void* obj, float x, float y);
using UiSetSizeFn = void(__thiscall*)(void* obj, float w, float h);
using UiStartSlideAnimFn = void(__thiscall*)(void* obj, uint32_t mode, uint32_t durationMs);

std::atomic<bool> g_installed{false};

ResolvedRootInitSites g_rootInitSites{};
std::atomic<uintptr_t> g_hardcodedRootClipRet{0};
std::atomic<uintptr_t> g_missionOverlay264Ret{0};
std::atomic<uintptr_t> g_missionOverlay268Ret{0};
std::atomic<uintptr_t> g_dragLayerSizeRet{0};
std::atomic<uintptr_t> g_dragInitSetPosRet{0};
std::atomic<uintptr_t> g_dragMoveSetPosRet{0};
std::atomic<uintptr_t> g_movieStripeOutBottomRet{0};

void* g_containerInitTarget = nullptr;
void* g_containerRenderTarget = nullptr;
void* g_uiSetSizeTarget = nullptr;
void* g_uiSetPosTarget = nullptr;
void* g_uiStartSlideAnimTarget = nullptr;

std::atomic<ContainerInitFn> g_origContainerInit{nullptr};
std::atomic<ContainerRenderFn> g_origContainerRender{nullptr};
std::atomic<UiSetSizeFn> g_origUiSetSize{nullptr};
std::atomic<UiSetPosFn> g_origUiSetPos{nullptr};
std::atomic<UiStartSlideAnimFn> g_origUiStartSlideAnim{nullptr};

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

void InvokeVirtualSetPos(void* obj, float x, float y) {
    if (!obj) {
        return;
    }
    void* const* const vtable = ReadField<void* const*>(obj, 0);
    if (!vtable || !vtable[kUiVtableSlotSetPos]) {
        return;
    }
    const auto fn = reinterpret_cast<UiSetPosFn>(vtable[kUiVtableSlotSetPos]);
    fn(obj, x, y);
}

void InvokeVirtualSetSize(void* obj, float w, float h) {
    if (!obj) {
        return;
    }
    void* const* const vtable = ReadField<void* const*>(obj, 0);
    if (!vtable || !vtable[kUiVtableSlotSetSize]) {
        return;
    }
    const auto fn = reinterpret_cast<UiSetSizeFn>(vtable[kUiVtableSlotSetSize]);
    fn(obj, w, h);
}

void __fastcall HookedContainerInit(void* root, void* /*edx*/) {
    ContainerInitFn orig = g_origContainerInit.load(std::memory_order_acquire);
    if (orig) {
        orig(root);
    }

    if (!root) {
        return;
    }

    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const RootScreenKind kind = ClassifyRootInitReturn(retAddr, g_rootInitSites);
    if (kind == RootScreenKind::Unknown) {
        return;
    }

    const RootContainerLayout layout = ComputeRootContainerLayout(kind, GetActiveDesignSpace());
    if (layout.apply) {
        ApplyRootContainerLayout(root, layout);
    }
}

HRESULT __fastcall HookedContainerRender(void* root, void* /*edx*/, UiRectF* clip) {
    ContainerRenderFn orig = g_origContainerRender.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    UiRectF expandedClip{};
    UiRectF* const effectiveClip = PrepareRootClipRect(
        clip,
        retAddr,
        g_hardcodedRootClipRet.load(std::memory_order_acquire),
        GetActiveDesignSpace(),
        expandedClip
    );
    return orig(root, effectiveClip);
}

void __fastcall HookedUiSetSize(void* obj, void* /*edx*/, float w, float h) {
    UiSetSizeFn orig = g_origUiSetSize.load(std::memory_order_acquire);
    if (!orig) {
        return;
    }

    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const UiVec2 resolved = ResolveUiSetSizeArgs(
        obj,
        w,
        h,
        retAddr,
        g_missionOverlay264Ret.load(std::memory_order_acquire),
        g_missionOverlay268Ret.load(std::memory_order_acquire),
        g_dragLayerSizeRet.load(std::memory_order_acquire),
        GetActiveDesignSpace()
    );
    orig(obj, resolved.x, resolved.y);
}

void __fastcall HookedUiSetPos(void* obj, void* /*edx*/, float x, float y) {
    UiSetPosFn orig = g_origUiSetPos.load(std::memory_order_acquire);
    if (!orig) {
        return;
    }

    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const DesignSpace& ds = GetActiveDesignSpace();
    AdjustMovieStripeOutSetPos(
        y,
        retAddr,
        g_movieStripeOutBottomRet.load(std::memory_order_acquire),
        ds
    );
    AdjustDragItemSetPos(
        obj,
        x,
        y,
        retAddr,
        g_dragInitSetPosRet.load(std::memory_order_acquire),
        g_dragMoveSetPosRet.load(std::memory_order_acquire),
        ds
    );
    orig(obj, x, y);
}

void __fastcall HookedUiStartSlideAnim(void* obj, void* /*edx*/, uint32_t mode, uint32_t durationMs) {
    UiStartSlideAnimFn orig = g_origUiStartSlideAnim.load(std::memory_order_acquire);
    if (!orig) {
        return;
    }

    const int32_t remainingBefore = obj ? ReadField<int32_t>(obj, kUiAnimRemainingMsOffset) : 1;
    orig(obj, mode, durationMs);

    if (obj && IsWidescreenDesignSpace(GetActiveDesignSpace())) {
        RebaseSlideAnimToParentBounds(obj, mode, durationMs, remainingBefore);
    }
}

void StoreResolvedRootSite(ResolvedRootInitSites& sites, RootScreenKind kind, uintptr_t retAddr) {
    switch (kind) {
        case RootScreenKind::Mission: sites.missionRet = retAddr; break;
        case RootScreenKind::Start: sites.startRet = retAddr; break;
        case RootScreenKind::Bunker: sites.bunkerRet = retAddr; break;
        case RootScreenKind::Loading: sites.loadingRet = retAddr; break;
        case RootScreenKind::Editor: sites.editorRet = retAddr; break;
        case RootScreenKind::Unknown: break;
    }
}

} // namespace

bool IsWidescreenDesignSpace(const DesignSpace& ds) {
    if (!std::isfinite(ds.w) || !std::isfinite(ds.h)) {
        return false;
    }
    if (ds.w < kStockDesignWidth || ds.h < kStockDesignHeight) {
        return false;
    }
    return ds.w > kStockDesignWidth || ds.h > kStockDesignHeight;
}

bool VerifyRootInitCallSite(
    const uint8_t* callInstrBytes,
    size_t availableBytes,
    uintptr_t returnVa,
    uintptr_t expectedContainerInitVa
) {
    if (!callInstrBytes || availableBytes < 5 || returnVa < 5 || expectedContainerInitVa == 0) {
        return false;
    }
    if (callInstrBytes[0] != 0xE8u) {
        return false;
    }
    int32_t rel32 = 0;
    std::memcpy(&rel32, callInstrBytes + 1, sizeof(rel32));
    const int64_t targetSigned = static_cast<int64_t>(returnVa) + static_cast<int64_t>(rel32);
    if (targetSigned <= 0) {
        return false;
    }
    return static_cast<uintptr_t>(targetSigned) == expectedContainerInitVa;
}

RootScreenKind ClassifyRootInitReturn(
    uintptr_t returnAddress,
    const ResolvedRootInitSites& sites
) {
    if (returnAddress == 0) {
        return RootScreenKind::Unknown;
    }
    if (sites.missionRet != 0 && returnAddress == sites.missionRet) {
        return RootScreenKind::Mission;
    }
    if (sites.startRet != 0 && returnAddress == sites.startRet) {
        return RootScreenKind::Start;
    }
    if (sites.bunkerRet != 0 && returnAddress == sites.bunkerRet) {
        return RootScreenKind::Bunker;
    }
    if (sites.loadingRet != 0 && returnAddress == sites.loadingRet) {
        return RootScreenKind::Loading;
    }
    if (sites.editorRet != 0 && returnAddress == sites.editorRet) {
        return RootScreenKind::Editor;
    }
    return RootScreenKind::Unknown;
}

RootContainerLayout ComputeRootContainerLayout(RootScreenKind kind, const DesignSpace& ds) {
    if (kind == RootScreenKind::Unknown || !IsWidescreenDesignSpace(ds)) {
        return RootContainerLayout{};
    }

    if (kind == RootScreenKind::Mission) {
        return RootContainerLayout{
            true,
            0.0f,
            0.0f,
            ds.w,
            ds.h,
            true,
        };
    }

    // Start (including child Credits), Bunker, Loading, and Editor stay 800x600 centered.
    return RootContainerLayout{
        true,
        (ds.w - kStockDesignWidth) * 0.5f,
        (ds.h - kStockDesignHeight) * 0.5f,
        kStockDesignWidth,
        kStockDesignHeight,
        false,
    };
}

void ApplyRootContainerLayout(void* root, const RootContainerLayout& layout) {
    if (!root || !layout.apply) {
        return;
    }

    InvokeVirtualSetSize(root, layout.width, layout.height);
    InvokeVirtualSetPos(root, layout.x, layout.y);

    if (layout.resizeFadeLayer) {
        void* const fadeLayer = ReadField<void*>(root, kRootFadeLayerOffset);
        if (fadeLayer) {
            InvokeVirtualSetSize(fadeLayer, layout.width, layout.height);
        }
    }
}

UiRectF* PrepareRootClipRect(
    UiRectF* clip,
    uintptr_t returnAddress,
    uintptr_t expectedHardcodedClipReturn,
    const DesignSpace& ds,
    UiRectF& expandedOut
) {
    if (!clip || expectedHardcodedClipReturn == 0 || returnAddress != expectedHardcodedClipReturn) {
        return clip;
    }
    if (!IsWidescreenDesignSpace(ds)) {
        return clip;
    }
    expandedOut = UiRectF{0.0f, 0.0f, ds.w, ds.h};
    return &expandedOut;
}

UiVec2 ResolveUiSetSizeArgs(
    void* obj,
    float w,
    float h,
    uintptr_t returnAddress,
    uintptr_t missionOverlay264Ret,
    uintptr_t missionOverlay268Ret,
    uintptr_t dragLayerSizeRet,
    const DesignSpace& ds
) {
    if (returnAddress == 0 || !IsWidescreenDesignSpace(ds)) {
        return UiVec2{w, h};
    }

    if ((missionOverlay264Ret != 0 && returnAddress == missionOverlay264Ret) ||
        (missionOverlay268Ret != 0 && returnAddress == missionOverlay268Ret)) {
        return UiVec2{ds.w, ds.h};
    }

    if (dragLayerSizeRet != 0 && returnAddress == dragLayerSizeRet) {
        if (obj) {
            void* const root = ReadField<void*>(obj, kUiParentOffset);
            if (root && ReadField<void*>(root, kRootDragLayerOffset) == obj) {
                const float rootW = ReadField<float>(root, kUiWidthOffset);
                const float rootH = ReadField<float>(root, kUiHeightOffset);
                if (std::isfinite(rootW) && std::isfinite(rootH) && rootW > 0.0f && rootH > 0.0f) {
                    return UiVec2{rootW, rootH};
                }
            }
        }
        return UiVec2{ds.w, ds.h};
    }

    return UiVec2{w, h};
}

bool AdjustDragItemSetPos(
    void* item,
    float& x,
    float& y,
    uintptr_t returnAddress,
    uintptr_t dragInitSetPosRet,
    uintptr_t dragMoveSetPosRet,
    const DesignSpace& ds
) {
    if (!item || returnAddress == 0 || !IsWidescreenDesignSpace(ds)) {
        return false;
    }

    const bool isDragInit = (dragInitSetPosRet != 0 && returnAddress == dragInitSetPosRet);
    const bool isDragMove = (dragMoveSetPosRet != 0 && returnAddress == dragMoveSetPosRet);
    if (!isDragInit && !isDragMove) {
        return false;
    }

    void* const layer = ReadField<void*>(item, kUiParentOffset);
    if (!layer) {
        return false;
    }

    void* const root = ReadField<void*>(layer, kUiParentOffset);
    if (!root) {
        return false;
    }

    if (ReadField<void*>(root, kRootDragLayerOffset) != layer ||
        ReadField<void*>(root, kRootDraggedItemOffset) != item) {
        return false;
    }

    const float originX = ReadField<float>(layer, kUiAbsXOffset);
    const float originY = ReadField<float>(layer, kUiAbsYOffset);
    if (!std::isfinite(originX) || !std::isfinite(originY)) {
        return false;
    }

    x -= originX;
    y -= originY;
    return true;
}

bool AdjustMovieStripeOutSetPos(
    float& y,
    uintptr_t returnAddress,
    uintptr_t movieStripeOutRet,
    const DesignSpace& ds
) {
    if (returnAddress == 0 || movieStripeOutRet == 0 || returnAddress != movieStripeOutRet) {
        return false;
    }
    if (!IsWidescreenDesignSpace(ds)) {
        return false;
    }
    y = ds.h;
    return true;
}

bool ComputeSlideAnimStartPos(
    uint32_t mode,
    float targetX,
    float targetY,
    float objWidth,
    float objHeight,
    float containerW,
    float containerH,
    UiVec2& outStart
) {
    (void)objWidth;
    if (!std::isfinite(targetX) || !std::isfinite(targetY) ||
        !std::isfinite(objHeight) ||
        !std::isfinite(containerW) || !std::isfinite(containerH) ||
        containerW <= 0.0f || containerH <= 0.0f) {
        return false;
    }
    if (containerW == kStockDesignWidth && containerH == kStockDesignHeight) {
        return false;
    }

    switch (mode) {
        case 1u: // Slide in from right edge (retail hardcoded 800.0f)
            outStart = UiVec2{containerW, targetY};
            return true;
        case 3u: // Slide in from bottom edge (retail hardcoded 600.0f)
            outStart = UiVec2{targetX, containerH};
            return true;
        case 5u: // Slide out from bottom edge (retail hardcoded 600.0f - height)
            outStart = UiVec2{targetX, containerH - objHeight};
            return true;
        default:
            return false;
    }
}

bool RebaseSlideAnimToParentBounds(
    void* obj,
    uint32_t mode,
    uint32_t durationMs,
    int32_t remainingBefore
) {
    if (!obj || remainingBefore > 0 || durationMs == 0u) {
        return false;
    }
    if (mode != 1u && mode != 3u && mode != 5u) {
        return false;
    }

    const int32_t remainingAfter = ReadField<int32_t>(obj, kUiAnimRemainingMsOffset);
    if (remainingAfter <= 0 || static_cast<uint32_t>(remainingAfter) != durationMs) {
        return false;
    }

    void* root = ReadField<void*>(obj, kUiParentOffset);
    if (!root) {
        return false;
    }
    for (int depth = 0; depth < 16; ++depth) {
        void* const nextParent = ReadField<void*>(root, kUiParentOffset);
        if (!nextParent || nextParent == root) {
            break;
        }
        root = nextParent;
    }

    const float containerW = ReadField<float>(root, kUiWidthOffset);
    const float containerH = ReadField<float>(root, kUiHeightOffset);
    const float targetX = ReadField<float>(obj, kUiAnimTargetXOffset);
    const float targetY = ReadField<float>(obj, kUiAnimTargetYOffset);
    const float objW = ReadField<float>(obj, kUiWidthOffset);
    const float objH = ReadField<float>(obj, kUiHeightOffset);

    UiVec2 startPos{};
    if (!ComputeSlideAnimStartPos(mode, targetX, targetY, objW, objH, containerW, containerH, startPos)) {
        return false;
    }

    InvokeVirtualSetPos(obj, startPos.x, startPos.y);

    const float localX = ReadField<float>(obj, kUiLocalXOffset);
    const float localY = ReadField<float>(obj, kUiLocalYOffset);
    const float denom = static_cast<float>(remainingAfter);
    WriteField<float>(obj, kUiAnimVelXOffset, (targetX - localX) / denom);
    WriteField<float>(obj, kUiAnimVelYOffset, (targetY - localY) / denom);
    return true;
}

bool InstallWidescreenUiPatch(const Config& cfg) {
    if (!cfg.widescreenHud) {
        BW_LOG_INFO("WidescreenUi: disabled via soa_bw.ini ([Display] WidescreenHud=0).");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const uintptr_t actualImageBase = reinterpret_cast<uintptr_t>(exeBase);
    const auto textSpan = FindModuleSection(exeBase, ".text");
    if (!textSpan || !textSpan->start || textSpan->size < 5) {
        BW_LOG_WARN("WidescreenUi: failed to locate .text section in main module.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const auto containerInitAddr =
        ScanModuleSectionUnique(exeBase, sig::kContainerInit.section, sig::kContainerInit.pattern);
    const auto rootRenderAddr =
        ScanModuleSectionUnique(exeBase, sig::kRootRender.section, sig::kRootRender.pattern);
    const auto hardcodedClipAddr =
        ScanModuleSectionUnique(exeBase, sig::kHardcodedRootClip.section, sig::kHardcodedRootClip.pattern);
    const auto uiSetPosAddr =
        ScanModuleSectionUnique(exeBase, sig::kUiSetPos.section, sig::kUiSetPos.pattern);
    const auto uiSetSizeAddr =
        ScanModuleSectionUnique(exeBase, sig::kUiSetSize.section, sig::kUiSetSize.pattern);
    const auto overlay264Addr =
        ScanModuleSectionUnique(exeBase, sig::kMissionOverlay264.section, sig::kMissionOverlay264.pattern);
    const auto overlay268Addr =
        ScanModuleSectionUnique(exeBase, sig::kMissionOverlay268.section, sig::kMissionOverlay268.pattern);
    const auto dragLayerSizeAddr =
        ScanModuleSectionUnique(exeBase, sig::kDragLayerSize.section, sig::kDragLayerSize.pattern);
    const auto dragInitSetPosAddr =
        ScanModuleSectionUnique(exeBase, sig::kDragInitSetPos.section, sig::kDragInitSetPos.pattern);
    const auto dragMoveSetPosAddr =
        ScanModuleSectionUnique(exeBase, sig::kDragMoveSetPos.section, sig::kDragMoveSetPos.pattern);
    const auto movieStripeOutAddr =
        ScanModuleSectionUnique(exeBase, sig::kMovieStripeOutBottom.section, sig::kMovieStripeOutBottom.pattern);
    const auto uiStartSlideAnimAddr =
        ScanModuleSectionUnique(exeBase, sig::kUiStartSlideAnim.section, sig::kUiStartSlideAnim.pattern);

    if (!containerInitAddr || !rootRenderAddr || !hardcodedClipAddr || !uiSetPosAddr ||
        !uiSetSizeAddr || !overlay264Addr || !overlay268Addr || !dragLayerSizeAddr ||
        !dragInitSetPosAddr || !dragMoveSetPosAddr || !movieStripeOutAddr || !uiStartSlideAnimAddr) {
        BW_LOG_WARN(
            "WidescreenUi: failed to resolve signatures (INIT=%d, RENDER=%d, CLIP=%d, POS=%d, SIZE=%d, O264=%d, O268=%d, DL=%d, DI=%d, DM=%d, MSO=%d, SLIDE=%d).",
            containerInitAddr.has_value() ? 1 : 0,
            rootRenderAddr.has_value() ? 1 : 0,
            hardcodedClipAddr.has_value() ? 1 : 0,
            uiSetPosAddr.has_value() ? 1 : 0,
            uiSetSizeAddr.has_value() ? 1 : 0,
            overlay264Addr.has_value() ? 1 : 0,
            overlay268Addr.has_value() ? 1 : 0,
            dragLayerSizeAddr.has_value() ? 1 : 0,
            dragInitSetPosAddr.has_value() ? 1 : 0,
            dragMoveSetPosAddr.has_value() ? 1 : 0,
            movieStripeOutAddr.has_value() ? 1 : 0,
            uiStartSlideAnimAddr.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    // Dynamically verify all 5 root CUIContainer::Init call-site RVAs (E8 rel32 -> CONTAINER_INIT).
    const uintptr_t textStart = reinterpret_cast<uintptr_t>(textSpan->start);
    const uintptr_t textEnd = textStart + textSpan->size;
    ResolvedRootInitSites resolvedSites{};

    for (const RootInitSiteSpec& spec : kRootInitSiteSpecs) {
        if (spec.returnRva < 5) {
            g_installed.store(false, std::memory_order_release);
            return false;
        }
        const uintptr_t retAddr = actualImageBase + static_cast<uintptr_t>(spec.returnRva);
        const uintptr_t callAddr = retAddr - 5u;
        if (callAddr < textStart || callAddr + 5u > textEnd) {
            BW_LOG_WARN(
                "WidescreenUi: root init site %s (RVA 0x%08X) lies outside .text section.",
                spec.name,
                static_cast<unsigned>(spec.returnRva)
            );
            g_installed.store(false, std::memory_order_release);
            return false;
        }

        const auto* callBytes = reinterpret_cast<const uint8_t*>(callAddr);
        if (!VerifyRootInitCallSite(callBytes, textEnd - callAddr, retAddr, *containerInitAddr)) {
            BW_LOG_WARN(
                "WidescreenUi: root init site %s (RVA 0x%08X) failed E8 call target verification.",
                spec.name,
                static_cast<unsigned>(spec.returnRva)
            );
            g_installed.store(false, std::memory_order_release);
            return false;
        }
        StoreResolvedRootSite(resolvedSites, spec.kind, retAddr);
    }

    g_rootInitSites = resolvedSites;
    g_hardcodedRootClipRet.store(*hardcodedClipAddr + sig::kHardcodedRootClipReturnOffset, std::memory_order_release);
    g_missionOverlay264Ret.store(*overlay264Addr + sig::kMissionOverlay264ReturnOffset, std::memory_order_release);
    g_missionOverlay268Ret.store(*overlay268Addr + sig::kMissionOverlay268ReturnOffset, std::memory_order_release);
    g_dragLayerSizeRet.store(*dragLayerSizeAddr + sig::kDragLayerSizeReturnOffset, std::memory_order_release);
    g_dragInitSetPosRet.store(*dragInitSetPosAddr + sig::kDragInitSetPosReturnOffset, std::memory_order_release);
    g_dragMoveSetPosRet.store(*dragMoveSetPosAddr + sig::kDragMoveSetPosReturnOffset, std::memory_order_release);
    g_movieStripeOutBottomRet.store(*movieStripeOutAddr + sig::kMovieStripeOutBottomReturnOffset, std::memory_order_release);

    auto installHook = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("WidescreenUi: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("WidescreenUi: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            return false;
        }
        return true;
    };

    if (!installHook(*containerInitAddr, reinterpret_cast<void*>(&HookedContainerInit), g_containerInitTarget, g_origContainerInit, "CUIContainer::Init") ||
        !installHook(*rootRenderAddr, reinterpret_cast<void*>(&HookedContainerRender), g_containerRenderTarget, g_origContainerRender, "CUIContainer::Render") ||
        !installHook(*uiSetSizeAddr, reinterpret_cast<void*>(&HookedUiSetSize), g_uiSetSizeTarget, g_origUiSetSize, "UIObject::SetSize") ||
        !installHook(*uiSetPosAddr, reinterpret_cast<void*>(&HookedUiSetPos), g_uiSetPosTarget, g_origUiSetPos, "UIObject::SetPos") ||
        !installHook(*uiStartSlideAnimAddr, reinterpret_cast<void*>(&HookedUiStartSlideAnim), g_uiStartSlideAnimTarget, g_origUiStartSlideAnim, "UIObject::StartSlideAnim")) {
        UninstallWidescreenUiPatch();
        return false;
    }

    BW_LOG_INFO(
        "WidescreenUi: active (Init=0x%08X, Render=0x%08X, SetSize=0x%08X, SetPos=0x%08X, SlideAnim=0x%08X, 5 root init sites verified).",
        static_cast<unsigned>(*containerInitAddr),
        static_cast<unsigned>(*rootRenderAddr),
        static_cast<unsigned>(*uiSetSizeAddr),
        static_cast<unsigned>(*uiSetPosAddr),
        static_cast<unsigned>(*uiStartSlideAnimAddr)
    );
    return true;
}

void UninstallWidescreenUiPatch() {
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

    removeHook(g_uiStartSlideAnimTarget, g_origUiStartSlideAnim);
    removeHook(g_uiSetPosTarget, g_origUiSetPos);
    removeHook(g_uiSetSizeTarget, g_origUiSetSize);
    removeHook(g_containerRenderTarget, g_origContainerRender);
    removeHook(g_containerInitTarget, g_origContainerInit);

    g_rootInitSites = ResolvedRootInitSites{};
    g_hardcodedRootClipRet.store(0, std::memory_order_release);
    g_missionOverlay264Ret.store(0, std::memory_order_release);
    g_missionOverlay268Ret.store(0, std::memory_order_release);
    g_dragLayerSizeRet.store(0, std::memory_order_release);
    g_dragInitSetPosRet.store(0, std::memory_order_release);
    g_dragMoveSetPosRet.store(0, std::memory_order_release);
    g_movieStripeOutBottomRet.store(0, std::memory_order_release);
}

} // namespace bw
