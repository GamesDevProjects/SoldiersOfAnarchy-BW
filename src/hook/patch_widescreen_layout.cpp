#include "hook/patch_widescreen_layout.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_design_space.h"
#include "hook/patch_widescreen_core.h"

#include <MinHook.h>
#include <intrin.h>
#include <windows.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>

#pragma intrinsic(_ReturnAddress)

namespace bw {

namespace {

using LayoutLoadFn = HRESULT(__thiscall*)(void* layout, void* stream);

std::atomic<bool> g_installed{false};
std::atomic<uintptr_t> g_missionLayoutLoadRet{0};
void* g_layoutLoadTarget = nullptr;
std::atomic<LayoutLoadFn> g_origLayoutLoad{nullptr};

void* g_startSkyRenderTarget = nullptr;
std::atomic<StartSkyRenderFn> g_origStartSkyRender{nullptr};
std::atomic<uintptr_t> g_d3dDeviceGlobalAddr{0};

// Verified CStartSky::Render instruction offsets & invariant bytes (identical in RU & EN v1.1.2.178).
constexpr uint8_t kStartSkyPrologue[12] = {
    0x83, 0xEC, 0x64,             // sub esp, 0x64
    0x53,                         // push ebx
    0x8B, 0xD9,                   // mov ebx, ecx
    0x56,                         // push esi
    0x8D, 0x44, 0x24, 0x08,       // lea eax, [esp+8]
    0x57,                         // push edi
};

constexpr size_t kStartSkyViewDeviceMovOffset = 0x76u; // A1 <disp32> (mov eax, [g_lpD3DDevice7])
constexpr uint8_t kStartSkyViewSetTransformTail[13] = {
    0x8D, 0x54, 0x24, 0x30,       // lea edx, [esp+0x30]
    0x52,                         // push edx
    0x6A, 0x02,                   // push 2 (D3DTRANSFORMSTATE_VIEW)
    0x8B, 0x08,                   // mov ecx, [eax]
    0x50,                         // push eax
    0xFF, 0x51, 0x2C,             // call [ecx+0x2C] (IDirect3DDevice7::SetTransform)
};

constexpr size_t kStartSkyTexDeviceMovOffset = 0x171u; // A1 <disp32> (mov eax, [g_lpD3DDevice7])
constexpr uint8_t kStartSkySetTextureTail[18] = {
    0x8B, 0x93, 0x44, 0x17, 0x00, 0x00, // mov edx, [ebx+0x1744]
    0x52,                               // push edx
    0x6A, 0x00,                         // push 0
    0x8B, 0x08,                         // mov ecx, [eax]
    0x50,                               // push eax
    0xFF, 0x91, 0x8C, 0x00, 0x00, 0x00, // call [ecx+0x8C] (IDirect3DDevice7::SetTexture)
};

constexpr size_t kStartSkyDipDeviceMovOffset = 0x192u; // A1 <disp32> (mov eax, [g_lpD3DDevice7])
constexpr uint8_t kStartSkyDipTail[6] = {
    0x8D, 0xBB, 0x44, 0x14, 0x00, 0x00, // lea edi, [ebx+0x1444]
};

constexpr size_t kStartSkyMinRequiredBytes =
    kStartSkyDipDeviceMovOffset + 5u + sizeof(kStartSkyDipTail);

// All 42 LAY_MISSION_* element names from LAY_MISSION_MAIN.lay (version 2).
// Matched strictly by exact ASCII name because numeric IDs repeat across records.
inline constexpr std::array<MissionLayoutRuleEntry, kMissionLayoutRuleCount> kMissionLayoutRules{{
    // TL (0, 0) - 5 elements
    {"LAY_MISSION_MINIMAP", MissionLayoutRule::TopLeft},
    {"LAY_MISSION_TIMEBOMBPANEL", MissionLayoutRule::TopLeft},
    {"LAY_MISSION_RADIOBOMBPANEL", MissionLayoutRule::TopLeft},
    {"LAY_MISSION_KAMERAMODE", MissionLayoutRule::TopLeft},
    {"LAY_MISSION_TIMEPANEL", MissionLayoutRule::TopLeft},

    // TR (dx, 0) - 3 elements
    {"LAY_MISSION_CHATEMPFANGEN", MissionLayoutRule::TopRight},
    {"LAY_MISSION_REPLAYTIME", MissionLayoutRule::TopRight},
    {"LAY_MISSION_DIALOG_POS1", MissionLayoutRule::TopRight},

    // TC (dx/2, 0) - 2 elements
    {"LAY_MISSION_DIALOG_POS2", MissionLayoutRule::TopCenter},
    {"LAY_MISSION_PAUSEMODUS", MissionLayoutRule::TopCenter},

    // BL (0, dy) - 9 elements
    {"LAY_MISSION_INVENTORYPANEL", MissionLayoutRule::BottomLeft},
    {"LAY_MISSION_SELECTION_SOLDIER", MissionLayoutRule::BottomLeft},
    {"LAY_MISSION_SELECTION_UNIT", MissionLayoutRule::BottomLeft},
    {"LAY_MISSION_LUFTSCHLAGPANEL", MissionLayoutRule::BottomLeft},
    {"LAY_MISSION_LUFTSCHLAGBUTTONFELD", MissionLayoutRule::BottomLeft},
    {"LAY_MISSION_SELECTION_INFO_SOLDIER", MissionLayoutRule::BottomLeft},
    {"LAY_MISSION_SELECTION_UNBORNKNIGHT", MissionLayoutRule::BottomLeft},
    {"LAY_MISSION_INVENTORYPANEL_UNBORNKNIGHT", MissionLayoutRule::BottomLeft},
    {"LAY_MISSION_BOXINFO", MissionLayoutRule::BottomLeft},

    // BC (dx/2, dy) - 1 element
    {"LAY_MISSION_QUICKSELECTION", MissionLayoutRule::BottomCenter},

    // BR (dx, dy) - 1 element
    {"LAY_MISSION_MISSIONSNAME", MissionLayoutRule::BottomRight},

    // RC (dx, dy/2) - 1 element
    {"LAY_MISSION_VIDEOPANEL", MissionLayoutRule::RightCenter},

    // C (dx/2, dy/2) - 14 elements (preserving retail LAY_MISSION_MISSIONTARGEST spelling)
    {"LAY_MISSION_FILEDIALOG", MissionLayoutRule::Center},
    {"LAY_MISSION_OPTIONS", MissionLayoutRule::Center},
    {"LAY_MISSION_EXIT", MissionLayoutRule::Center},
    {"LAY_MISSION_SECURITY", MissionLayoutRule::Center},
    {"LAY_MISSION_KEYHELP", MissionLayoutRule::Center},
    {"LAY_MISSION_TRACKLIST", MissionLayoutRule::Center},
    {"LAY_MISSION_PAUSE", MissionLayoutRule::Center},
    {"LAY_MISSION_MISSIONTARGEST", MissionLayoutRule::Center},
    {"LAY_MISSION_OPTIONSKEYHELP", MissionLayoutRule::Center},
    {"LAY_MISSION_MISSIONCOMPLETE", MissionLayoutRule::Center},
    {"LAY_MISSION_MISSIONFAILED", MissionLayoutRule::Center},
    {"LAY_MISSION_DIALOGHISTORY", MissionLayoutRule::Center},
    {"LAY_MISSION_MULTIPLAYER_WAITING", MissionLayoutRule::Center},
    {"LAY_MISSION_ICONHELP", MissionLayoutRule::Center},

    // Dynamic popups (leave untouched) - 2 elements
    {"LAY_MISSION_KONTEXTMENUE", MissionLayoutRule::Untouched},
    {"LAY_MISSION_ATTACKCONTEXT", MissionLayoutRule::Untouched},

    // Special stretch rules - 4 elements
    {"LAY_MISSION_MOVIECUT1", MissionLayoutRule::StretchTopBar},
    {"LAY_MISSION_MOVIECUT2", MissionLayoutRule::StretchBottomBar},
    {"LAY_MISSION_CHATSENDEN", MissionLayoutRule::StretchBottomBar},
    {"LAY_MISSION_MULTIPLAYER_STATISTIK", MissionLayoutRule::StretchRightColumn},
}};

template <typename T>
T ReadField(const void* base, size_t offset) {
    T val{};
    std::memcpy(&val, static_cast<const uint8_t*>(base) + offset, sizeof(T));
    return val;
}

bool HasActiveWidescreenDimensions(float dw, float dh) {
    if (!std::isfinite(dw) || !std::isfinite(dh)) {
        return false;
    }
    if (dw < kStockDesignWidth || dh < kStockDesignHeight) {
        return false;
    }
    return dw > kStockDesignWidth || dh > kStockDesignHeight;
}

HRESULT __fastcall HookedLayoutLoad(void* layout, void* /*edx*/, void* stream) {
    LayoutLoadFn orig = g_origLayoutLoad.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const HRESULT hr = orig(layout, stream);
    const uintptr_t expectedRet = g_missionLayoutLoadRet.load(std::memory_order_acquire);

    if (ShouldReflowLayoutLoad(static_cast<long>(hr), retAddr, expectedRet, layout)) {
        const DesignSpace& ds = GetActiveDesignSpace();
        const MissionLayoutReflowStats stats = ReflowMissionLayoutObject(layout, ds.w, ds.h);
        if (!stats.validSpan) {
            BW_LOG_WARN(
                "WidescreenLayout: rejected invalid LayoutRecord span during mission layout load (layout=0x%08X).",
                static_cast<unsigned>(reinterpret_cast<uintptr_t>(layout))
            );
        } else if (HasActiveWidescreenDimensions(ds.w, ds.h)) {
            BW_LOG_INFO(
                "WidescreenLayout: reflowed LAY_MISSION_MAIN.lay for %.0fx%.0f (total=%zu, matched=%zu, modified=%zu, unknown=%zu).",
                static_cast<double>(ds.w),
                static_cast<double>(ds.h),
                stats.totalRecords,
                stats.matchedRecords,
                stats.modifiedRecords,
                stats.unknownRecords
            );
        }
    }

    return hr;
}

void* ReadLiveD3DDevice7(uintptr_t d3dDeviceGlobalAddr) noexcept {
    if (d3dDeviceGlobalAddr == 0) {
        return nullptr;
    }
    void* device = nullptr;
    std::memcpy(&device, reinterpret_cast<const void*>(d3dDeviceGlobalAddr), sizeof(device));
    return device;
}

HRESULT __fastcall HookedStartSkyRender(void* sky, void* /*edx*/) {
    StartSkyRenderFn orig = g_origStartSkyRender.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    void* const d3dDevice = ReadLiveD3DDevice7(g_d3dDeviceGlobalAddr.load(std::memory_order_acquire));
    return static_cast<HRESULT>(
        ExecuteStartSkyRenderWithViewportClip(sky, orig, d3dDevice, GetActiveDesignSpace())
    );
}

} // namespace

std::span<const MissionLayoutRuleEntry> GetMissionLayoutRules() {
    return kMissionLayoutRules;
}

std::optional<MissionLayoutRule> LookupMissionLayoutRule(std::string_view name) {
    if (name.empty()) {
        return std::nullopt;
    }
    for (const MissionLayoutRuleEntry& entry : kMissionLayoutRules) {
        if (entry.name == name) {
            return entry.rule;
        }
    }
    return std::nullopt;
}

std::optional<MissionLayoutLoadTargets> ResolveMissionLayoutLoadTargets(
    const uint8_t* siteBytes,
    size_t availableBytes,
    uintptr_t siteVa
) {
    if (!siteBytes || siteVa == 0 || availableBytes < sig::kMissionLayoutLoadReturnOffset) {
        return std::nullopt;
    }
    if (siteBytes[sig::kMissionLayoutLoadCallOffset] != 0xE8u) {
        return std::nullopt;
    }

    int32_t rel32 = 0;
    std::memcpy(&rel32, siteBytes + sig::kMissionLayoutLoadCallOffset + 1u, sizeof(rel32));

    const uintptr_t returnAddr = siteVa + sig::kMissionLayoutLoadReturnOffset;
    const int64_t targetSigned = static_cast<int64_t>(returnAddr) + static_cast<int64_t>(rel32);
    if (targetSigned <= 0 ||
        targetSigned > static_cast<int64_t>(std::numeric_limits<uintptr_t>::max())) {
        return std::nullopt;
    }

    return MissionLayoutLoadTargets{
        static_cast<uintptr_t>(targetSigned),
        returnAddr,
    };
}

std::optional<StartSkyBindings> ResolveStartSkyBindings(
    const uint8_t* textBytes,
    size_t textSize,
    uintptr_t textBaseVa,
    uintptr_t startRenderVa
) {
    if (!textBytes || textSize == 0 || textBaseVa == 0 || startRenderVa < textBaseVa) {
        return std::nullopt;
    }

    const uintptr_t startOffset = startRenderVa - textBaseVa;
    if (startOffset > textSize ||
        textSize - startOffset < sig::kStartRenderSkyReturnOffset) {
        return std::nullopt;
    }

    const uint8_t* const startSite = textBytes + startOffset;
    if (startSite[sig::kStartRenderSkyCallOffset] != 0xE8u) {
        return std::nullopt;
    }

    int32_t rel32 = 0;
    std::memcpy(&rel32, startSite + sig::kStartRenderSkyCallOffset + 1u, sizeof(rel32));

    const uintptr_t callReturnVa = startRenderVa + sig::kStartRenderSkyReturnOffset;
    const int64_t skyVaSigned = static_cast<int64_t>(callReturnVa) + static_cast<int64_t>(rel32);
    if (skyVaSigned < static_cast<int64_t>(textBaseVa) ||
        skyVaSigned > static_cast<int64_t>(std::numeric_limits<uintptr_t>::max())) {
        return std::nullopt;
    }

    const uintptr_t skyVa = static_cast<uintptr_t>(skyVaSigned);
    const uintptr_t skyOffset = skyVa - textBaseVa;
    if (skyOffset > textSize || textSize - skyOffset < kStartSkyMinRequiredBytes) {
        return std::nullopt;
    }

    const uint8_t* const skyBytes = textBytes + skyOffset;
    if (std::memcmp(skyBytes, kStartSkyPrologue, sizeof(kStartSkyPrologue)) != 0) {
        return std::nullopt;
    }

    auto readMovEaxGlobal = [&](size_t movOff, const uint8_t* expectedTail, size_t tailSize) -> std::optional<uint32_t> {
        if (skyBytes[movOff] != 0xA1u) {
            return std::nullopt;
        }
        if (std::memcmp(skyBytes + movOff + 5u, expectedTail, tailSize) != 0) {
            return std::nullopt;
        }
        uint32_t globalVa = 0;
        std::memcpy(&globalVa, skyBytes + movOff + 1u, sizeof(globalVa));
        if (globalVa == 0u) {
            return std::nullopt;
        }
        return globalVa;
    };

    const auto devView = readMovEaxGlobal(
        kStartSkyViewDeviceMovOffset,
        kStartSkyViewSetTransformTail,
        sizeof(kStartSkyViewSetTransformTail)
    );
    const auto devTex = readMovEaxGlobal(
        kStartSkyTexDeviceMovOffset,
        kStartSkySetTextureTail,
        sizeof(kStartSkySetTextureTail)
    );
    const auto devDip = readMovEaxGlobal(
        kStartSkyDipDeviceMovOffset,
        kStartSkyDipTail,
        sizeof(kStartSkyDipTail)
    );

    if (!devView || !devTex || !devDip || *devView != *devTex || *devView != *devDip) {
        return std::nullopt;
    }

    return StartSkyBindings{
        skyVa,
        static_cast<uintptr_t>(*devView),
    };
}

std::optional<D3DViewport7> ComputeStartMenuViewportRect(
    const D3DViewport7& savedVp,
    const DesignSpace& ds
) {
    if (savedVp.dwWidth == 0u || savedVp.dwHeight == 0u) {
        return std::nullopt;
    }
    if (!HasActiveWidescreenDimensions(ds.w, ds.h)) {
        return std::nullopt;
    }

    const double dw = static_cast<double>(ds.w);
    const double dh = static_cast<double>(ds.h);
    const double rootX = (dw - static_cast<double>(kStockDesignWidth)) * 0.5;
    const double rootY = (dh - static_cast<double>(kStockDesignHeight)) * 0.5;

    const double vpW = static_cast<double>(savedVp.dwWidth);
    const double vpH = static_cast<double>(savedVp.dwHeight);

    const auto clampPixelEdge = [](double px, uint32_t maxDim) -> uint32_t {
        if (!std::isfinite(px) || px <= 0.0) {
            return 0u;
        }
        const double rounded = std::floor(px + 0.5);
        if (rounded >= static_cast<double>(maxDim)) {
            return maxDim;
        }
        return static_cast<uint32_t>(rounded);
    };

    const uint32_t relLeft = clampPixelEdge((rootX / dw) * vpW, savedVp.dwWidth);
    const uint32_t relRight = clampPixelEdge(
        ((rootX + static_cast<double>(kStockDesignWidth)) / dw) * vpW,
        savedVp.dwWidth
    );
    const uint32_t relTop = clampPixelEdge((rootY / dh) * vpH, savedVp.dwHeight);
    const uint32_t relBottom = clampPixelEdge(
        ((rootY + static_cast<double>(kStockDesignHeight)) / dh) * vpH,
        savedVp.dwHeight
    );

    if (relRight <= relLeft || relBottom <= relTop) {
        return std::nullopt;
    }

    const uint32_t newW = relRight - relLeft;
    const uint32_t newH = relBottom - relTop;

    if (relLeft == 0u && relTop == 0u && newW == savedVp.dwWidth && newH == savedVp.dwHeight) {
        return std::nullopt;
    }

    if (relLeft > std::numeric_limits<uint32_t>::max() - savedVp.dwX ||
        relTop > std::numeric_limits<uint32_t>::max() - savedVp.dwY) {
        return std::nullopt;
    }

    D3DViewport7 menuVp{};
    menuVp.dwX = savedVp.dwX + relLeft;
    menuVp.dwY = savedVp.dwY + relTop;
    menuVp.dwWidth = newW;
    menuVp.dwHeight = newH;
    menuVp.dvMinZ = savedVp.dvMinZ;
    menuVp.dvMaxZ = savedVp.dvMaxZ;
    return menuVp;
}

ScopedStartSkyViewportClip::ScopedStartSkyViewportClip(
    void* d3dDevice7,
    const DesignSpace& ds
) noexcept
    : device_(d3dDevice7) {
    if (!device_) {
        return;
    }

    void* const* const vtable = ReadField<void* const*>(device_, 0);
    if (!vtable) {
        return;
    }

    const auto getVp = reinterpret_cast<D3DDevice7ViewportFn>(vtable[kD3DDevice7VtableSlotGetViewport]);
    const auto setVp = reinterpret_cast<D3DDevice7ViewportFn>(vtable[kD3DDevice7VtableSlotSetViewport]);
    if (!getVp || !setVp) {
        return;
    }

    D3DViewport7 saved{};
    if (getVp(device_, &saved) < 0) {
        return;
    }

    const auto clipped = ComputeStartMenuViewportRect(saved, ds);
    if (!clipped) {
        return;
    }

    D3DViewport7 target = *clipped;
    if (setVp(device_, &target) < 0) {
        return;
    }

    savedVp_ = saved;
    setVp_ = setVp;
    applied_ = true;
}

ScopedStartSkyViewportClip::~ScopedStartSkyViewportClip() {
    if (applied_ && device_ && setVp_) {
        setVp_(device_, &savedVp_);
        applied_ = false;
    }
}

long ExecuteStartSkyRenderWithViewportClip(
    void* sky,
    StartSkyRenderFn orig,
    void* d3dDevice7,
    const DesignSpace& ds
) {
    if (!orig) {
        return static_cast<long>(E_FAIL);
    }
    ScopedStartSkyViewportClip clipGuard(d3dDevice7, ds);
    return orig(sky);
}

bool ShouldReflowLayoutLoad(
    long hr,
    uintptr_t returnAddress,
    uintptr_t expectedMissionLayoutReturnAddress,
    const void* layout
) {
    if (!layout || hr < 0) {
        return false;
    }
    if (expectedMissionLayoutReturnAddress == 0 || returnAddress == 0) {
        return false;
    }
    return returnAddress == expectedMissionLayoutReturnAddress;
}

bool ValidateLayoutRecordSpan(
    const LayoutRecord* begin,
    const LayoutRecord* end,
    size_t& countOut
) {
    countOut = 0;
    if (!begin || !end) {
        return false;
    }

    const uintptr_t beginAddr = reinterpret_cast<uintptr_t>(begin);
    const uintptr_t endAddr = reinterpret_cast<uintptr_t>(end);
    if ((beginAddr % alignof(LayoutRecord)) != 0u) {
        return false;
    }
    if (endAddr < beginAddr) {
        return false;
    }

    const uintptr_t byteSpan = endAddr - beginAddr;
    if ((byteSpan % sizeof(LayoutRecord)) != 0u) {
        return false;
    }

    const size_t count = static_cast<size_t>(byteSpan / sizeof(LayoutRecord));
    if (count > kMaxLayoutRecordCount) {
        return false;
    }

    countOut = count;
    return true;
}

bool ReflowMissionLayoutRecord(
    LayoutRecord& rec,
    std::string_view name,
    float dw,
    float dh
) {
    if (!HasActiveWidescreenDimensions(dw, dh)) {
        return false;
    }

    const auto rule = LookupMissionLayoutRule(name);
    if (!rule) {
        return false;
    }

    const float dx = dw - kStockDesignWidth;
    const float dy = dh - kStockDesignHeight;
    const float halfDx = dx * 0.5f;
    const float halfDy = dy * 0.5f;

    float dLeft = 0.0f;
    float dRight = 0.0f;
    float dTop = 0.0f;
    float dBottom = 0.0f;

    switch (*rule) {
        case MissionLayoutRule::TopLeft:
        case MissionLayoutRule::Untouched:
            return false;
        case MissionLayoutRule::TopRight:
            dLeft = dx;
            dRight = dx;
            break;
        case MissionLayoutRule::TopCenter:
            dLeft = halfDx;
            dRight = halfDx;
            break;
        case MissionLayoutRule::BottomLeft:
            dTop = dy;
            dBottom = dy;
            break;
        case MissionLayoutRule::BottomCenter:
            dLeft = halfDx;
            dRight = halfDx;
            dTop = dy;
            dBottom = dy;
            break;
        case MissionLayoutRule::BottomRight:
            dLeft = dx;
            dRight = dx;
            dTop = dy;
            dBottom = dy;
            break;
        case MissionLayoutRule::RightCenter:
            dLeft = dx;
            dRight = dx;
            dTop = halfDy;
            dBottom = halfDy;
            break;
        case MissionLayoutRule::Center:
            dLeft = halfDx;
            dRight = halfDx;
            dTop = halfDy;
            dBottom = halfDy;
            break;
        case MissionLayoutRule::StretchTopBar:
            dRight = dx;
            break;
        case MissionLayoutRule::StretchBottomBar:
            dRight = dx;
            dTop = dy;
            dBottom = dy;
            break;
        case MissionLayoutRule::StretchRightColumn:
            dLeft = dx;
            dRight = dx;
            dBottom = dy;
            break;
    }

    if (dLeft == 0.0f && dRight == 0.0f && dTop == 0.0f && dBottom == 0.0f) {
        return false;
    }

    if (dLeft != 0.0f) {
        rec.left += dLeft;
    }
    if (dRight != 0.0f) {
        rec.right += dRight;
    }
    if (dTop != 0.0f) {
        rec.top += dTop;
    }
    if (dBottom != 0.0f) {
        rec.bottom += dBottom;
    }
    return true;
}

MissionLayoutReflowStats ReflowMissionLayoutRecords(
    LayoutRecord* begin,
    LayoutRecord* end,
    float dw,
    float dh
) {
    MissionLayoutReflowStats stats{};
    size_t count = 0;
    if (!ValidateLayoutRecordSpan(begin, end, count)) {
        return stats;
    }

    stats.validSpan = true;
    stats.totalRecords = count;

    if (!HasActiveWidescreenDimensions(dw, dh)) {
        return stats;
    }

    for (size_t i = 0; i < count; ++i) {
        LayoutRecord& rec = begin[i];
        if (!rec.name || rec.nameLength == 0u || rec.nameLength > kMaxLayoutNameLength) {
            ++stats.unknownRecords;
            continue;
        }

        const std::string_view name(rec.name, rec.nameLength);
        if (!LookupMissionLayoutRule(name).has_value()) {
            ++stats.unknownRecords;
            continue;
        }

        ++stats.matchedRecords;
        if (ReflowMissionLayoutRecord(rec, name, dw, dh)) {
            ++stats.modifiedRecords;
        }
    }

    return stats;
}

MissionLayoutReflowStats ReflowMissionLayoutObject(
    void* layout,
    float dw,
    float dh
) {
    if (!layout) {
        return MissionLayoutReflowStats{};
    }

    auto* const begin = ReadField<LayoutRecord*>(layout, kLayoutRecordsBeginOffset);
    auto* const end = ReadField<LayoutRecord*>(layout, kLayoutRecordsEndOffset);
    return ReflowMissionLayoutRecords(begin, end, dw, dh);
}

bool InstallWidescreenLayoutPatch(const Config& cfg) {
    if (!cfg.widescreenHud) {
        BW_LOG_INFO("WidescreenLayout: disabled via soa_bw.ini ([Display] WidescreenHud=0).");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto textSpan = FindModuleSection(exeBase, ".text");
    if (!textSpan || !textSpan->start || textSpan->size < sig::kMissionLayoutLoadReturnOffset) {
        BW_LOG_WARN("WidescreenLayout: failed to locate .text section in main module.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const auto siteAddr = ScanModuleSectionUnique(
        exeBase,
        sig::kMissionLayoutLoadCall.section,
        sig::kMissionLayoutLoadCall.pattern
    );
    if (!siteAddr) {
        BW_LOG_WARN("WidescreenLayout: failed to resolve MISSION_LAYOUT_LOAD_CALL signature.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const uintptr_t textStart = reinterpret_cast<uintptr_t>(textSpan->start);
    const uintptr_t textEnd = textStart + textSpan->size;
    if (*siteAddr < textStart || *siteAddr + sig::kMissionLayoutLoadReturnOffset > textEnd) {
        BW_LOG_WARN(
            "WidescreenLayout: MISSION_LAYOUT_LOAD_CALL (0x%08X) lies outside .text bounds.",
            static_cast<unsigned>(*siteAddr)
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const auto targets = ResolveMissionLayoutLoadTargets(
        reinterpret_cast<const uint8_t*>(*siteAddr),
        textEnd - *siteAddr,
        *siteAddr
    );
    if (!targets || targets->layoutLoadAddr < textStart || targets->layoutLoadAddr >= textEnd) {
        BW_LOG_WARN(
            "WidescreenLayout: failed to decode LayoutLoad E8 target from 0x%08X.",
            static_cast<unsigned>(*siteAddr)
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_missionLayoutLoadRet.store(targets->returnAddr, std::memory_order_release);

    void* const target = reinterpret_cast<void*>(targets->layoutLoadAddr);
    void* orig = nullptr;
    const MH_STATUS createSt = MH_CreateHook(target, reinterpret_cast<void*>(&HookedLayoutLoad), &orig);
    if (createSt != MH_OK) {
        BW_LOG_ERROR("WidescreenLayout: MH_CreateHook(LayoutLoad) failed: %d", static_cast<int>(createSt));
        g_missionLayoutLoadRet.store(0, std::memory_order_release);
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_layoutLoadTarget = target;
    g_origLayoutLoad.store(reinterpret_cast<LayoutLoadFn>(orig), std::memory_order_release);

    const MH_STATUS enableSt = MH_EnableHook(target);
    if (enableSt != MH_OK) {
        BW_LOG_ERROR("WidescreenLayout: MH_EnableHook(LayoutLoad) failed: %d", static_cast<int>(enableSt));
        UninstallWidescreenLayoutPatch();
        return false;
    }

    BW_LOG_INFO(
        "WidescreenLayout: active (Site=0x%08X, Ret=0x%08X, LayoutLoad=0x%08X, rules=%zu).",
        static_cast<unsigned>(*siteAddr),
        static_cast<unsigned>(targets->returnAddr),
        static_cast<unsigned>(targets->layoutLoadAddr),
        kMissionLayoutRules.size()
    );

    // Stage 1 Polish (S1-12): hook CStartSky::Render to clip the Start menu 3D scrolling sky
    // to the centered 4:3 menu rectangle. Resolved via the post-prologue call site so it stays
    // compatible with patch_render_pass hooking CY2KStart::Render (kStartRender).
    const auto startSkyCallAddr = ScanModuleSectionUnique(
        exeBase,
        sig::kStartSkyCallSite.section,
        sig::kStartSkyCallSite.pattern
    );
    const auto dataSpan = FindModuleSection(exeBase, ".data");
    if (!startSkyCallAddr || !dataSpan || !dataSpan->start || dataSpan->size < sizeof(void*) ||
        *startSkyCallAddr < textStart + sig::kStartRenderSkyCallOffset) {
        BW_LOG_WARN(
            "WidescreenLayout: failed to locate START_SKY_CALL_SITE or .data section; Start menu sky viewport clipping inactive."
        );
        return true;
    }

    const uintptr_t startRenderVa = *startSkyCallAddr - sig::kStartRenderSkyCallOffset;
    const auto skyBindings = ResolveStartSkyBindings(
        textSpan->start,
        textSpan->size,
        textStart,
        startRenderVa
    );
    const uintptr_t dataStart = reinterpret_cast<uintptr_t>(dataSpan->start);
    const uintptr_t dataEnd = dataStart + dataSpan->size;
    if (!skyBindings ||
        skyBindings->startSkyRenderAddr < textStart ||
        skyBindings->startSkyRenderAddr >= textEnd ||
        skyBindings->d3dDeviceGlobalAddr < dataStart ||
        skyBindings->d3dDeviceGlobalAddr + sizeof(void*) > dataEnd) {
        BW_LOG_WARN(
            "WidescreenLayout: failed to resolve CStartSky::Render bindings from 0x%08X; Start menu sky viewport clipping inactive.",
            static_cast<unsigned>(*startSkyCallAddr)
        );
        return true;
    }

    void* const skyTarget = reinterpret_cast<void*>(skyBindings->startSkyRenderAddr);
    void* skyOrig = nullptr;
    const MH_STATUS skyCreateSt = MH_CreateHook(
        skyTarget,
        reinterpret_cast<void*>(&HookedStartSkyRender),
        &skyOrig
    );
    if (skyCreateSt != MH_OK) {
        BW_LOG_WARN(
            "WidescreenLayout: MH_CreateHook(CStartSky::Render) failed: %d; Start menu sky viewport clipping inactive.",
            static_cast<int>(skyCreateSt)
        );
        return true;
    }

    g_d3dDeviceGlobalAddr.store(skyBindings->d3dDeviceGlobalAddr, std::memory_order_release);
    g_startSkyRenderTarget = skyTarget;
    g_origStartSkyRender.store(reinterpret_cast<StartSkyRenderFn>(skyOrig), std::memory_order_release);

    const MH_STATUS skyEnableSt = MH_EnableHook(skyTarget);
    if (skyEnableSt != MH_OK) {
        BW_LOG_WARN(
            "WidescreenLayout: MH_EnableHook(CStartSky::Render) failed: %d; Start menu sky viewport clipping inactive.",
            static_cast<int>(skyEnableSt)
        );
        MH_RemoveHook(skyTarget);
        g_startSkyRenderTarget = nullptr;
        g_origStartSkyRender.store(nullptr, std::memory_order_release);
        g_d3dDeviceGlobalAddr.store(0, std::memory_order_release);
        return true;
    }

    BW_LOG_INFO(
        "WidescreenLayout: StartSky viewport clip active (CallSite=0x%08X, StartSkyRender=0x%08X, D3DDeviceGlobal=0x%08X).",
        static_cast<unsigned>(*startSkyCallAddr),
        static_cast<unsigned>(skyBindings->startSkyRenderAddr),
        static_cast<unsigned>(skyBindings->d3dDeviceGlobalAddr)
    );
    return true;
}

void UninstallWidescreenLayoutPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    if (g_startSkyRenderTarget) {
        MH_DisableHook(g_startSkyRenderTarget);
        MH_RemoveHook(g_startSkyRenderTarget);
        g_startSkyRenderTarget = nullptr;
    }
    g_origStartSkyRender.store(nullptr, std::memory_order_release);
    g_d3dDeviceGlobalAddr.store(0, std::memory_order_release);

    if (g_layoutLoadTarget) {
        MH_DisableHook(g_layoutLoadTarget);
        MH_RemoveHook(g_layoutLoadTarget);
        g_layoutLoadTarget = nullptr;
    }
    g_origLayoutLoad.store(nullptr, std::memory_order_release);
    g_missionLayoutLoadRet.store(0, std::memory_order_release);
}

} // namespace bw
