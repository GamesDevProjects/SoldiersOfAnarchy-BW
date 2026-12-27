#include "hook/patch_loot_highlight.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_input_guard.h"
#include "hook/bw_runtime.h"
#include "hook/patch_render_pass.h"
#include "hook/patch_window_focus.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace bw {

namespace {

std::atomic<bool> g_installed{false};
std::atomic<bool> g_featureEnabled{false};
std::atomic<int> g_highlightKey{VK_MENU};
std::atomic<uintptr_t> g_objectLibrarySlotAddr{0u};
std::atomic<uintptr_t> g_playerLibrarySlotAddr{0u};

template <typename T>
T ReadPodField(const uint8_t* base, size_t offset) noexcept {
    T val{};
    std::memcpy(&val, base + offset, sizeof(T));
    return val;
}

bool IsGameWindowForeground() noexcept {
    HWND const fg = GetForegroundWindow();
    if (!fg) {
        return false;
    }
    HWND const mainHwnd = static_cast<HWND>(GetTrackedMainWindow());
    if (mainHwnd != nullptr) {
        return fg == mainHwnd;
    }
    // Fallback when patch_window_focus is inactive (stock Fullscreen + KeepFocus=0).
    DWORD fgPid = 0u;
    GetWindowThreadProcessId(fg, &fgPid);
    return fgPid != 0u && fgPid == GetCurrentProcessId();
}

// SEH-isolated pure POD helper protecting against transient teardown/null pointers in retail globals.
uint32_t SafeCollectVisibleLootMarkersFromSlots(
    uintptr_t objectLibrarySlotAddr,
    uintptr_t playerLibrarySlotAddr,
    BwDx7LootMarker* outMarkers,
    uint32_t maxMarkers
) noexcept {
    if (objectLibrarySlotAddr == 0u || playerLibrarySlotAddr == 0u ||
        !outMarkers || maxMarkers == 0u) {
        return 0u;
    }
    __try {
        const void* const objectLibrary = *reinterpret_cast<const void* const*>(objectLibrarySlotAddr);
        const void* const playerLibrary = *reinterpret_cast<const void* const*>(playerLibrarySlotAddr);
        if (!objectLibrary || !playerLibrary) {
            return 0u;
        }
        return CollectVisibleLootMarkers(objectLibrary, playerLibrary, outMarkers, maxMarkers);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
}

void OnPreWorldEndLoot(dx7_bridge::SceneMode mode) noexcept {
    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();

    if (!g_installed.load(std::memory_order_acquire)) {
        bridge.SubmitLootMarkers(nullptr, 0u);
        return;
    }

    const bool featureEnabled = g_featureEnabled.load(std::memory_order_acquire);
    const bool isMission = (mode == dx7_bridge::SceneMode::Mission);
    void* const mission = isMission ? GetActiveMission() : nullptr;

    LootHighlightGateContext gate{};
    gate.sceneMode = mode;
    gate.featureEnabled = featureEnabled;
    gate.hasMission = (mission != nullptr);
    gate.windowForeground = featureEnabled && isMission && gate.hasMission && IsGameWindowForeground();

    const int key = g_highlightKey.load(std::memory_order_acquire);
    gate.highlightKeyHeld = gate.windowForeground && ((GetAsyncKeyState(key) & 0x8000) != 0);
    gate.missionHotkeyAllowed = gate.highlightKeyHeld && IsMissionHotkeyAllowed(mission);

    if (!ShouldCollectLootMarkers(gate)) {
        bridge.SubmitLootMarkers(nullptr, 0u);
        return;
    }

    const uintptr_t objLibSlot = g_objectLibrarySlotAddr.load(std::memory_order_acquire);
    const uintptr_t playerLibSlot = g_playerLibrarySlotAddr.load(std::memory_order_acquire);

    BwDx7LootMarker markers[dx7_bridge::kMaxSubmittedLootMarkers]{};
    const uint32_t count = SafeCollectVisibleLootMarkersFromSlots(
        objLibSlot,
        playerLibSlot,
        markers,
        dx7_bridge::kMaxSubmittedLootMarkers
    );

    if (count > 0u) {
        bridge.SubmitLootMarkers(markers, count);
    } else {
        bridge.SubmitLootMarkers(nullptr, 0u);
    }
}

void OnMissionLifecycleChanged(void* previousMission, void* currentMission) {
    if (previousMission != currentMission) {
        GetRenderPassBridgeClient().SubmitLootMarkers(nullptr, 0u);
    }
}

} // namespace

bool ShouldCollectLootMarkers(const LootHighlightGateContext& ctx) noexcept {
    return ctx.sceneMode == dx7_bridge::SceneMode::Mission &&
           ctx.featureEnabled &&
           ctx.windowForeground &&
           ctx.hasMission &&
           ctx.missionHotkeyAllowed &&
           ctx.highlightKeyHeld;
}

bool ValidateAndSearchVisibilityList(
    const RetailVisibilityList* list,
    const void* needle,
    bool& outFound
) noexcept {
    outFound = false;
    if (!list || !needle) {
        return false;
    }

    const RetailVisibilityNode* const head = list->head;
    const uint32_t size = list->size;
    if (!head || size > kMaxVisibilityListNodes) {
        return false;
    }

    const RetailVisibilityNode* prev = head;
    const RetailVisibilityNode* cur = head->next;
    bool found = false;

    for (uint32_t i = 0u; i < size; ++i) {
        if (!cur || cur == head) {
            return false;
        }
        if (cur->prev != prev) {
            return false;
        }
        if (cur->value == nullptr) {
            return false;
        }
        if (cur->value == needle) {
            found = true;
        }
        prev = cur;
        cur = cur->next;
    }

    if (cur != head || head->prev != prev) {
        return false;
    }

    outFound = found;
    return true;
}

bool VisibilityListContains(const RetailVisibilityList* list, const void* needle) noexcept {
    bool found = false;
    return ValidateAndSearchVisibilityList(list, needle, found) && found;
}

const void* ResolveLocalPlayer(const void* playerLibrary) noexcept {
    if (!playerLibrary) {
        return nullptr;
    }

    const auto* const bytes = static_cast<const uint8_t*>(playerLibrary);
    const uintptr_t beginAddr = ReadPodField<uintptr_t>(bytes, kPlayerLibraryVecBeginOffset);
    const uintptr_t endAddr = ReadPodField<uintptr_t>(bytes, kPlayerLibraryVecEndOffset);

    if (beginAddr == 0u || endAddr <= beginAddr) {
        return nullptr;
    }
    if ((beginAddr % sizeof(void*)) != 0u) {
        return nullptr;
    }
    const uintptr_t span = endAddr - beginAddr;
    if ((span % sizeof(void*)) != 0u) {
        return nullptr;
    }

    const size_t count = span / sizeof(void*);
    if (count == 0u || count > kMaxPlayerLibraryEntries) {
        return nullptr;
    }

    const auto* const players = reinterpret_cast<const void* const*>(beginAddr);
    const void* localPlayer = nullptr;
    uint32_t matchCount = 0u;

    for (size_t i = 0u; i < count; ++i) {
        const void* const player = players[i];
        if (!player) {
            continue;
        }
        const auto* const playerBytes = static_cast<const uint8_t*>(player);
        const uint32_t isLocal = ReadPodField<uint32_t>(playerBytes, kPlayerIsLocalFlagOffset);
        if (isLocal == 1u) {
            localPlayer = player;
            ++matchCount;
            if (matchCount > 1u) {
                return nullptr;
            }
        }
    }

    if (matchCount != 1u || !localPlayer) {
        return nullptr;
    }

    const void* const cachedLocal = ReadPodField<const void*>(bytes, kPlayerLibraryCachedLocalOffset);
    if (cachedLocal != nullptr && cachedLocal != localPlayer) {
        return nullptr;
    }

    return localPlayer;
}

uint32_t CollectVisibleLootMarkers(
    const void* objectLibrary,
    const void* playerLibrary,
    BwDx7LootMarker* outMarkers,
    uint32_t maxMarkers
) noexcept {
    if (!objectLibrary || !playerLibrary || !outMarkers || maxMarkers == 0u) {
        return 0u;
    }

    const uint32_t cap = std::min(maxMarkers, dx7_bridge::kMaxSubmittedLootMarkers);
    const void* const localPlayer = ResolveLocalPlayer(playerLibrary);
    if (!localPlayer) {
        return 0u;
    }

    const auto* const libBytes = static_cast<const uint8_t*>(objectLibrary);
    const uintptr_t beginAddr = ReadPodField<uintptr_t>(libBytes, kObjectLibraryVecBeginOffset);
    const uintptr_t endAddr = ReadPodField<uintptr_t>(libBytes, kObjectLibraryVecEndOffset);

    if (beginAddr == 0u || endAddr <= beginAddr) {
        return 0u;
    }
    if ((beginAddr % sizeof(void*)) != 0u) {
        return 0u;
    }
    const uintptr_t span = endAddr - beginAddr;
    if ((span % sizeof(void*)) != 0u) {
        return 0u;
    }

    const size_t objCount = span / sizeof(void*);
    if (objCount == 0u || objCount > kMaxObjectLibraryEntries) {
        return 0u;
    }

    const auto* const objects = reinterpret_cast<const void* const*>(beginAddr);
    uint32_t outCount = 0u;

    for (size_t i = 0u; i < objCount && outCount < cap; ++i) {
        const void* const obj = objects[i];
        if (!obj) {
            continue;
        }
        const auto* const objBytes = static_cast<const uint8_t*>(obj);

        // 1. Strict direct type check (ONLY 0x05 CY2KKIAdd and 0x0B CY2KKIBox).
        //    All other types, including mines/bombs (0x0A/0x0C/0x10/0x11), are strictly excluded.
        const uint32_t typeId = ReadPodField<uint32_t>(objBytes, kLootObjTypeIdOffset);
        uint32_t kind = 0u;
        float zLift = 0.0f;

        if (typeId == kLootObjTypeGroundItem) {
            const void* const payload = ReadPodField<const void*>(objBytes, kLootObjItemPayloadOffset);
            if (!payload) {
                continue;
            }
            kind = dx7_bridge::kLootMarkerKindItem;
            zLift = kLootMarkerItemZLift;
        } else if (typeId == kLootObjTypeSupplyCrate) {
            const uintptr_t crateBegin = ReadPodField<uintptr_t>(objBytes, kLootObjCrateItemsBeginOffset);
            const uintptr_t crateEnd = ReadPodField<uintptr_t>(objBytes, kLootObjCrateItemsEndOffset);
            if (crateBegin == 0u || crateEnd <= crateBegin) {
                continue;
            }
            if ((crateBegin % sizeof(void*)) != 0u) {
                continue;
            }
            const uintptr_t crateSpan = crateEnd - crateBegin;
            if ((crateSpan % sizeof(void*)) != 0u) {
                continue;
            }
            const size_t itemCount = crateSpan / sizeof(void*);
            if (itemCount == 0u || itemCount > kMaxCrateItemEntries) {
                continue;
            }
            kind = dx7_bridge::kLootMarkerKindCrate;
            zLift = kLootMarkerCrateZLift;
        } else {
            continue;
        }

        // 2. Active & visible flags (+0xB4 and +0xB5 must both be non-zero).
        const uint8_t activeFlag = ReadPodField<uint8_t>(objBytes, kLootObjActiveFlagOffset);
        const uint8_t visibleFlag = ReadPodField<uint8_t>(objBytes, kLootObjVisibleFlagOffset);
        if (activeFlag == 0u || visibleFlag == 0u) {
            continue;
        }

        // 3. Per-player FoW visibility check (fail-closed on any corrupt/null list).
        const RetailVisibilityList visList =
            ReadPodField<RetailVisibilityList>(objBytes, kLootObjVisibilityListOffset);
        if (!VisibilityListContains(&visList, localPlayer)) {
            continue;
        }

        // 4. Pickup-exclusion list check (fail-closed on any corrupt/null list OR localPlayer match).
        const RetailVisibilityList exclList =
            ReadPodField<RetailVisibilityList>(objBytes, kLootObjExclusionListOffset);
        bool excluded = false;
        if (!ValidateAndSearchVisibilityList(&exclList, localPlayer, excluded) || excluded) {
            continue;
        }

        // 5. World coordinates (+0x54 / +0x58 / +0x5C) + vertical kind lift.
        const float x = ReadPodField<float>(objBytes, kLootObjPosXOffset);
        const float y = ReadPodField<float>(objBytes, kLootObjPosYOffset);
        const float z = ReadPodField<float>(objBytes, kLootObjPosZOffset);
        const float liftedZ = z + zLift;
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(liftedZ)) {
            continue;
        }

        // 6. Append marker.
        outMarkers[outCount].pos[0] = x;
        outMarkers[outCount].pos[1] = y;
        outMarkers[outCount].pos[2] = liftedZ;
        outMarkers[outCount].kind = kind;
        ++outCount;
    }

    return outCount;
}

bool InstallLootHighlightPatch(const Config& cfg) {
    if (!cfg.enabled || !cfg.controls.lootHighlight) {
        BW_LOG_INFO("LootHighlight: disabled via soa_bw.ini; no collector installed.");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto objLibMatch = ScanModuleSectionUnique(
        exeBase, sig::kObjectLibrarySlot.section, sig::kObjectLibrarySlot.pattern);
    const auto playerLibMatch = ScanModuleSectionUnique(
        exeBase, sig::kPlayerLibrarySlot.section, sig::kPlayerLibrarySlot.pattern);
    const auto dataSection = FindModuleSection(exeBase, ".data");

    if (!objLibMatch || !playerLibMatch || !dataSection) {
        BW_LOG_WARN(
            "LootHighlight: failed to resolve required signatures (OBJ_LIB=%d, PLAYER_LIB=%d, DATA=%d).",
            objLibMatch.has_value() ? 1 : 0,
            playerLibMatch.has_value() ? 1 : 0,
            dataSection.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const auto objLibSlotVa = sig::DecodeObjectLibrarySlotVa(
        reinterpret_cast<const uint8_t*>(*objLibMatch),
        16u
    );
    const auto playerLibSlotVa = sig::DecodePlayerLibrarySlotVa(
        reinterpret_cast<const uint8_t*>(*playerLibMatch),
        16u
    );
    if (!objLibSlotVa || !playerLibSlotVa) {
        BW_LOG_ERROR("LootHighlight: failed to decode library slot VAs from AoB matches.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    if (dataSection->size < sizeof(void*)) {
        BW_LOG_ERROR("LootHighlight: .data section is smaller than pointer size.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const uintptr_t dataStart = reinterpret_cast<uintptr_t>(dataSection->start);
    const uintptr_t dataEnd = dataStart + dataSection->size;
    const uintptr_t maxSlotAddr = dataEnd - sizeof(void*);
    const uintptr_t objSlotAddr = static_cast<uintptr_t>(*objLibSlotVa);
    const uintptr_t playerSlotAddr = static_cast<uintptr_t>(*playerLibSlotVa);

    if (dataEnd < dataStart ||
        objSlotAddr < dataStart || objSlotAddr > maxSlotAddr ||
        playerSlotAddr < dataStart || playerSlotAddr > maxSlotAddr) {
        BW_LOG_ERROR(
            "LootHighlight: decoded library slots (Obj=0x%08X, Player=0x%08X) lie outside .data [0x%08X, 0x%08X).",
            static_cast<unsigned>(objSlotAddr),
            static_cast<unsigned>(playerSlotAddr),
            static_cast<unsigned>(dataStart),
            static_cast<unsigned>(dataEnd)
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const int clampedKey = std::clamp(cfg.controls.lootHighlightKey, 1, 254);
    g_objectLibrarySlotAddr.store(objSlotAddr, std::memory_order_release);
    g_playerLibrarySlotAddr.store(playerSlotAddr, std::memory_order_release);
    g_highlightKey.store(clampedKey, std::memory_order_release);
    g_featureEnabled.store(true, std::memory_order_release);

    RegisterMissionLifecycleCallback(&OnMissionLifecycleChanged);
    SetPreWorldEndLootCallback(&OnPreWorldEndLoot);

    BW_LOG_INFO(
        "LootHighlight: active (ObjectLibSlot=0x%08X, PlayerLibSlot=0x%08X, Key=VK_%d).",
        static_cast<unsigned>(objSlotAddr),
        static_cast<unsigned>(playerSlotAddr),
        clampedKey
    );
    return true;
}

void UninstallLootHighlightPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    g_featureEnabled.store(false, std::memory_order_release);
    SetPreWorldEndLootCallback(nullptr);
    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChanged);
    g_objectLibrarySlotAddr.store(0u, std::memory_order_release);
    g_playerLibrarySlotAddr.store(0u, std::memory_order_release);
    GetRenderPassBridgeClient().SubmitLootMarkers(nullptr, 0u);
}

} // namespace bw
