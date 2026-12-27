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
    return true;
}

void UninstallWidescreenLayoutPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    if (g_layoutLoadTarget) {
        MH_DisableHook(g_layoutLoadTarget);
        MH_RemoveHook(g_layoutLoadTarget);
        g_layoutLoadTarget = nullptr;
    }
    g_origLayoutLoad.store(nullptr, std::memory_order_release);
    g_missionLayoutLoadRet.store(0, std::memory_order_release);
}

} // namespace bw
