#ifdef BW_ENABLE_CAPTURE_AB

#include "hook/patch_capture_dev.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_design_space.h"
#include "hook/bw_game_state.h"
#include "hook/bw_input_guard.h"
#include "hook/bw_runtime.h"
#include "hook/patch_loot_highlight.h"
#include "hook/patch_widescreen_core.h"
#include "hook/patch_window_focus.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>

namespace bw {

namespace {

using HandleMessageFn = LRESULT(__thiscall*)(void* self, HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
using ObjLibCreateObjectFn = void*(__thiscall*)(void* objLib, uint32_t templateId, uint8_t registerInLib);
using ObjLibRemoveObjectFn = void(__thiscall*)(void* objLib, void* obj, uint8_t deleteFlag);
using ObjSetFlagF0Fn = void(__thiscall*)(void* obj, uint8_t flag);
using ObjCheckCollisionFn = uint8_t(__thiscall*)(void* obj);
using RetailOperatorDeleteFn = void(__cdecl*)(void* ptr);
using MinimapRefresh1Fn = HRESULT(__thiscall*)(void* minimapMgr);
using MinimapRefresh2Fn = void(__thiscall*)(void* minimapMgr);
using WorldPickR1Fn = HRESULT(__thiscall*)(void* world, float designX, float designY, PickVec* outVec);

using ObjInitFn = HRESULT(__thiscall*)(void* obj);
using ObjPlaceOnMapFn = void(__thiscall*)(void* obj, float x, float y);
using ObjSetPosFn = void(__thiscall*)(void* obj, float x, float y);
using ObjPostInitFn = HRESULT(__thiscall*)(void* obj);
using ObjFindFreePosFn = uint8_t(__thiscall*)(void* obj, float x, float y, float* outX, float* outY);
using ObjSetPlayerFn = void(__thiscall*)(void* obj, void* player);

// Verified retail struct & vtable offsets (identical in RU & EN v1.1.2.178).
constexpr size_t kObjPosXOffset = 0x54u;
constexpr size_t kObjPosYOffset = 0x58u;
constexpr size_t kObjPosZOffset = 0x5Cu;
constexpr size_t kMissionMinimapMgrOffset = 0x240u;

constexpr size_t kVtblInitOffset = 0x2Cu;
constexpr size_t kVtblPlaceOnMapOffset = 0x64u;
constexpr size_t kVtblSetPosOffset = 0x68u;
constexpr size_t kVtblPostInitOffset = 0x120u; // RU 0x007176B0 / EN 0x007176F0 across all 26 vehicle classes.
constexpr size_t kVtblFindFreePosOffset = 0x194u;
constexpr size_t kVtblSetPlayerOffset = 0x27Cu;

constexpr size_t kMaxPickEntries = 4096u;

struct CaptureDevBindings {
    uintptr_t objectLibrarySlotAddr = 0u;
    uintptr_t playerLibrarySlotAddr = 0u;
    uintptr_t worldSlotAddr = 0u;
    ObjLibCreateObjectFn createObjectFn = nullptr;
    ObjLibRemoveObjectFn removeObjectFn = nullptr;
    ObjSetFlagF0Fn setFlagF0Fn = nullptr;
    ObjCheckCollisionFn checkCollisionFn = nullptr;
    RetailOperatorDeleteFn retailOperatorDeleteFn = nullptr;
    MinimapRefresh1Fn minimapRefresh1Fn = nullptr;
    MinimapRefresh2Fn minimapRefresh2Fn = nullptr;
    WorldPickR1Fn pickR1Fn = nullptr;

    bool IsResolved() const noexcept {
        return objectLibrarySlotAddr != 0u &&
               playerLibrarySlotAddr != 0u &&
               worldSlotAddr != 0u &&
               createObjectFn != nullptr &&
               removeObjectFn != nullptr &&
               setFlagF0Fn != nullptr &&
               checkCollisionFn != nullptr &&
               retailOperatorDeleteFn != nullptr &&
               minimapRefresh1Fn != nullptr &&
               minimapRefresh2Fn != nullptr &&
               pickR1Fn != nullptr;
    }
};

enum class SpawnOutcome : uint8_t {
    Success = 0,
    MissingGlobals,
    CreateFailed,
    InitFailed,
    CollisionFailed,
    SehException,
};

std::atomic<bool> g_installed{false};
std::atomic<bool> g_captureEnabled{false};
std::atomic<int> g_spawnVehicleKey{VK_F8};
std::atomic<bool> g_pendingSpawn{false};
std::atomic<HWND> g_lastHandleMessageHwnd{nullptr};

void* g_handleMessageTarget = nullptr;
std::atomic<HandleMessageFn> g_origHandleMessage{nullptr};

CaptureDevBindings g_bindings{};
std::mutex g_cycleMutex;
CaptureVehicleCycle g_vehicleCycle{};

bool IsAltF4KeyMessage(UINT uMsg, WPARAM wParam, LPARAM lParam) noexcept {
    return (uMsg == WM_SYSKEYDOWN || uMsg == WM_SYSKEYUP) &&
           wParam == VK_F4 &&
           ((static_cast<uint32_t>(lParam) & (1u << 29)) != 0u);
}

HWND ResolveForegroundGameWindow() noexcept {
    HWND const fg = GetForegroundWindow();
    if (!fg) {
        return nullptr;
    }
    HWND const mainHwnd = static_cast<HWND>(GetTrackedMainWindow());
    if (mainHwnd != nullptr) {
        return (fg == mainHwnd) ? mainHwnd : nullptr;
    }
    HWND const msgHwnd = g_lastHandleMessageHwnd.load(std::memory_order_acquire);
    if (msgHwnd != nullptr) {
        return (fg == msgHwnd) ? msgHwnd : nullptr;
    }
    DWORD fgPid = 0u;
    GetWindowThreadProcessId(fg, &fgPid);
    return (fgPid != 0u && fgPid == GetCurrentProcessId()) ? fg : nullptr;
}

LRESULT __fastcall HookedHandleMessage(
    void* self,
    void* /*edx*/,
    HWND hWnd,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam
) {
    if (hWnd != nullptr) {
        g_lastHandleMessageHwnd.store(hWnd, std::memory_order_release);
    }

    const bool captureEnabled = g_captureEnabled.load(std::memory_order_acquire);
    if (captureEnabled) {
        const int spawnKey = g_spawnVehicleKey.load(std::memory_order_acquire);
        if (ShouldTriggerCaptureSpawnKey(captureEnabled, spawnKey, uMsg, wParam, lParam)) {
            g_pendingSpawn.store(true, std::memory_order_release);
        }
        if (ShouldSuppressCaptureFKey(captureEnabled, uMsg, wParam, lParam)) {
            return 0;
        }
    }

    HandleMessageFn orig = g_origHandleMessage.load(std::memory_order_acquire);
    if (!orig) {
        return 0;
    }
    return orig(self, hWnd, uMsg, wParam, lParam);
}

void OnMissionLifecycleChanged(void* previousMission, void* currentMission) {
    if (previousMission != currentMission) {
        g_pendingSpawn.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_cycleMutex);
        g_vehicleCycle.Reset();
    }
}

// SEH-isolated POD helper: calls CLandscape::PickR1 and always frees vec.begin via retail operator delete.
bool SafePickGroundAtDesignPoint(
    const CaptureDevBindings& b,
    float designX,
    float designY,
    float& outWorldX,
    float& outWorldY
) noexcept {
    outWorldX = 0.0f;
    outWorldY = 0.0f;
    if (!b.IsResolved()) {
        return false;
    }

    PickVec vec{};
    bool ok = false;
    __try {
        void* const world = *reinterpret_cast<void* const*>(b.worldSlotAddr);
        if (world != nullptr) {
            const HRESULT hr = b.pickR1Fn(world, designX, designY, &vec);
            if (SUCCEEDED(hr) && vec.begin != nullptr && vec.end != nullptr) {
                ok = ExtractGroundPickPoint(vec.begin, vec.end, outWorldX, outWorldY);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }

    if (vec.begin != nullptr) {
        __try {
            b.retailOperatorDeleteFn(vec.begin);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        vec.begin = nullptr;
        vec.end = nullptr;
        vec.cap = nullptr;
    }
    return ok;
}

// SEH-isolated POD helper executing the canonical retail live vehicle spawn sequence.
SpawnOutcome SafeSpawnVehicleAt(
    const CaptureDevBindings& b,
    void* mission,
    uint32_t templateId,
    float x,
    float y,
    float& outFinalX,
    float& outFinalY,
    float& outFinalZ
) noexcept {
    outFinalX = x;
    outFinalY = y;
    outFinalZ = 0.0f;
    if (!b.IsResolved() || !mission || !std::isfinite(x) || !std::isfinite(y)) {
        return SpawnOutcome::MissingGlobals;
    }

    __try {
        void* const objLib = *reinterpret_cast<void* const*>(b.objectLibrarySlotAddr);
        const void* const playerLib = *reinterpret_cast<const void* const*>(b.playerLibrarySlotAddr);
        if (!objLib || !playerLib) {
            return SpawnOutcome::MissingGlobals;
        }

        void* const localPlayer = const_cast<void*>(ResolveLocalPlayer(playerLib));
        if (!localPlayer) {
            return SpawnOutcome::MissingGlobals;
        }

        void* const obj = b.createObjectFn(objLib, templateId, 1u);
        if (!obj) {
            return SpawnOutcome::CreateFailed;
        }

        *reinterpret_cast<float*>(static_cast<uint8_t*>(obj) + kObjPosXOffset) = x;
        *reinterpret_cast<float*>(static_cast<uint8_t*>(obj) + kObjPosYOffset) = y;
        b.setFlagF0Fn(obj, 0u);

        void* const* const vtbl = *reinterpret_cast<void* const* const*>(obj);
        if (!vtbl) {
            b.removeObjectFn(objLib, obj, 1u);
            return SpawnOutcome::InitFailed;
        }

        const auto setPlayerFn = reinterpret_cast<ObjSetPlayerFn>(vtbl[kVtblSetPlayerOffset / sizeof(void*)]);
        const auto initFn = reinterpret_cast<ObjInitFn>(vtbl[kVtblInitOffset / sizeof(void*)]);
        const auto findFreePosFn = reinterpret_cast<ObjFindFreePosFn>(vtbl[kVtblFindFreePosOffset / sizeof(void*)]);
        const auto setPosFn = reinterpret_cast<ObjSetPosFn>(vtbl[kVtblSetPosOffset / sizeof(void*)]);
        const auto placeOnMapFn = reinterpret_cast<ObjPlaceOnMapFn>(vtbl[kVtblPlaceOnMapOffset / sizeof(void*)]);
        const auto postInitFn = reinterpret_cast<ObjPostInitFn>(vtbl[kVtblPostInitOffset / sizeof(void*)]);
        if (!setPlayerFn || !initFn || !findFreePosFn || !setPosFn || !placeOnMapFn || !postInitFn) {
            b.removeObjectFn(objLib, obj, 1u);
            return SpawnOutcome::InitFailed;
        }

        // Assign local player BEFORE Init().
        setPlayerFn(obj, localPlayer);

        const HRESULT initHr = initFn(obj);
        if (FAILED(initHr)) {
            b.removeObjectFn(objLib, obj, 1u);
            return SpawnOutcome::InitFailed;
        }

        float fx = x;
        float fy = y;
        if (b.checkCollisionFn(obj) != 0u) {
            b.setFlagF0Fn(obj, 1u);
            float candX = x;
            float candY = y;
            const uint8_t found = findFreePosFn(obj, x, y, &candX, &candY);
            b.setFlagF0Fn(obj, 0u);

            if (found == 0u || !std::isfinite(candX) || !std::isfinite(candY)) {
                b.removeObjectFn(objLib, obj, 1u);
                return SpawnOutcome::CollisionFailed;
            }

            fx = candX;
            fy = candY;
            setPosFn(obj, fx, fy);

            if (b.checkCollisionFn(obj) != 0u) {
                b.removeObjectFn(objLib, obj, 1u);
                return SpawnOutcome::CollisionFailed;
            }
        }

        placeOnMapFn(obj, fx, fy);

        void* const minimapMgr = *reinterpret_cast<void* const*>(
            static_cast<const uint8_t*>(mission) + kMissionMinimapMgrOffset
        );
        if (minimapMgr != nullptr) {
            (void)b.minimapRefresh1Fn(minimapMgr);
            b.minimapRefresh2Fn(minimapMgr);
        }

        b.setFlagF0Fn(obj, 1u);
        // Finalize terrain alignment (Z + render matrix), world spatial bounds,
        // visibility flag, child subobjects, and multi-turret state (matches Editor 0x565817).
        (void)postInitFn(obj);

        outFinalX = fx;
        outFinalY = fy;
        outFinalZ = *reinterpret_cast<const float*>(static_cast<const uint8_t*>(obj) + kObjPosZOffset);
        return SpawnOutcome::Success;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return SpawnOutcome::SehException;
    }
}

const char* SpawnOutcomeName(SpawnOutcome outcome) noexcept {
    switch (outcome) {
        case SpawnOutcome::Success: return "Success";
        case SpawnOutcome::MissingGlobals: return "MissingGlobals";
        case SpawnOutcome::CreateFailed: return "CreateFailed";
        case SpawnOutcome::InitFailed: return "InitFailed";
        case SpawnOutcome::CollisionFailed: return "CollisionFailed";
        case SpawnOutcome::SehException: return "SehException";
    }
    return "Unknown";
}

} // namespace

bool ShouldSuppressCaptureFKey(
    bool captureEnabled,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam
) noexcept {
    if (!captureEnabled) {
        return false;
    }
    const bool isKeyMsg =
        uMsg == WM_KEYDOWN ||
        uMsg == WM_KEYUP ||
        uMsg == WM_SYSKEYDOWN ||
        uMsg == WM_SYSKEYUP;
    if (!isKeyMsg) {
        return false;
    }
    if (wParam < VK_F1 || wParam > VK_F12) {
        return false;
    }
    if (IsAltF4KeyMessage(uMsg, wParam, lParam)) {
        return false;
    }
    return true;
}

bool ShouldTriggerCaptureSpawnKey(
    bool captureEnabled,
    int spawnVehicleKey,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam
) noexcept {
    if (!captureEnabled || spawnVehicleKey < 1 || spawnVehicleKey > 254) {
        return false;
    }
    if (uMsg != WM_KEYDOWN && uMsg != WM_SYSKEYDOWN) {
        return false;
    }
    if (wParam != static_cast<WPARAM>(spawnVehicleKey)) {
        return false;
    }
    if (IsAltF4KeyMessage(uMsg, wParam, lParam)) {
        return false;
    }
    // Reject auto-repeat keydown events (bit 30 = previous key state).
    return (static_cast<uint32_t>(lParam) & (1u << 30)) == 0u;
}

bool ClientCursorToDesignSpace(
    int32_t clientX,
    int32_t clientY,
    int32_t clientW,
    int32_t clientH,
    float designW,
    float designH,
    float& outDesignX,
    float& outDesignY
) noexcept {
    outDesignX = 0.0f;
    outDesignY = 0.0f;
    if (clientW <= 0 || clientH <= 0) {
        return false;
    }
    if (clientX < 0 || clientX >= clientW || clientY < 0 || clientY >= clientH) {
        return false;
    }
    if (!std::isfinite(designW) || !std::isfinite(designH) ||
        designW <= 0.0f || designH <= 0.0f) {
        return false;
    }
    const float dx = static_cast<float>(clientX) * designW / static_cast<float>(clientW);
    const float dy = static_cast<float>(clientY) * designH / static_cast<float>(clientH);
    if (!std::isfinite(dx) || !std::isfinite(dy)) {
        return false;
    }
    outDesignX = dx;
    outDesignY = dy;
    return true;
}

bool ExtractGroundPickPoint(
    const PickEntry* begin,
    const PickEntry* end,
    float& outX,
    float& outY
) noexcept {
    outX = 0.0f;
    outY = 0.0f;
    if (!begin || !end || end <= begin) {
        return false;
    }
    const uintptr_t beginAddr = reinterpret_cast<uintptr_t>(begin);
    const uintptr_t endAddr = reinterpret_cast<uintptr_t>(end);
    const uintptr_t span = endAddr - beginAddr;
    if ((span % sizeof(PickEntry)) != 0u) {
        return false;
    }
    const size_t count = span / sizeof(PickEntry);
    if (count == 0u || count > kMaxPickEntries) {
        return false;
    }

    for (size_t i = 0u; i < count; ++i) {
        const PickEntry& entry = begin[i];
        if (entry.hitObj == nullptr &&
            std::isfinite(entry.x) &&
            std::isfinite(entry.y)) {
            outX = entry.x;
            outY = entry.y;
            return true;
        }
    }
    return false;
}

bool InstallCaptureDevPatch(const Config& cfg) {
    if (!cfg.enabled || !cfg.captureEnabled) {
        BW_LOG_INFO("CaptureDev: disabled via soa_bw.ini; no capture dev hooks installed.");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto textSection = FindModuleSection(exeBase, ".text");
    const auto dataSection = FindModuleSection(exeBase, ".data");

    const auto handleMsgAddr = ScanModuleSectionUnique(
        exeBase, sig::kMessageHandlerMinimize1.section, sig::kMessageHandlerMinimize1.pattern);
    const auto objLibMatch = ScanModuleSectionUnique(
        exeBase, sig::kObjectLibrarySlot.section, sig::kObjectLibrarySlot.pattern);
    const auto playerLibMatch = ScanModuleSectionUnique(
        exeBase, sig::kPlayerLibrarySlot.section, sig::kPlayerLibrarySlot.pattern);
    const auto createObjAddr = ScanModuleSectionUnique(
        exeBase, sig::kObjLibCreateObject.section, sig::kObjLibCreateObject.pattern);
    const auto removeObjAddr = ScanModuleSectionUnique(
        exeBase, sig::kObjLibRemoveObject.section, sig::kObjLibRemoveObject.pattern);
    const auto setFlagF0Addr = ScanModuleSectionUnique(
        exeBase, sig::kObjSetFlagF0.section, sig::kObjSetFlagF0.pattern);
    const auto checkColAddr = ScanModuleSectionUnique(
        exeBase, sig::kObjCheckCollision.section, sig::kObjCheckCollision.pattern);
    const auto opDeleteSiteAddr = ScanModuleSectionUnique(
        exeBase, sig::kRetailOperatorDeleteSite.section, sig::kRetailOperatorDeleteSite.pattern);
    const auto minimap1Addr = ScanModuleSectionUnique(
        exeBase, sig::kMinimapRefresh1.section, sig::kMinimapRefresh1.pattern);
    const auto minimap2Addr = ScanModuleSectionUnique(
        exeBase, sig::kMinimapRefresh2.section, sig::kMinimapRefresh2.pattern);
    const auto pickR1SiteAddr = ScanModuleSectionUnique(
        exeBase, sig::kWorldPickR1Site.section, sig::kWorldPickR1Site.pattern);

    if (!textSection || !dataSection || !handleMsgAddr || !objLibMatch || !playerLibMatch ||
        !createObjAddr || !removeObjAddr || !setFlagF0Addr || !checkColAddr ||
        !opDeleteSiteAddr || !minimap1Addr || !minimap2Addr || !pickR1SiteAddr) {
        BW_LOG_WARN(
            "CaptureDev: failed to resolve required signatures (MSG=%d, OBJLIB=%d, PLRLIB=%d, "
            "CREATE=%d, REMOVE=%d, FLAGF0=%d, COL=%d, DEL=%d, MM1=%d, MM2=%d, PICK=%d).",
            handleMsgAddr.has_value() ? 1 : 0,
            objLibMatch.has_value() ? 1 : 0,
            playerLibMatch.has_value() ? 1 : 0,
            createObjAddr.has_value() ? 1 : 0,
            removeObjAddr.has_value() ? 1 : 0,
            setFlagF0Addr.has_value() ? 1 : 0,
            checkColAddr.has_value() ? 1 : 0,
            opDeleteSiteAddr.has_value() ? 1 : 0,
            minimap1Addr.has_value() ? 1 : 0,
            minimap2Addr.has_value() ? 1 : 0,
            pickR1SiteAddr.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const auto objLibSlotVa = sig::DecodeObjectLibrarySlotVa(
        reinterpret_cast<const uint8_t*>(*objLibMatch), 16u);
    const auto playerLibSlotVa = sig::DecodePlayerLibrarySlotVa(
        reinterpret_cast<const uint8_t*>(*playerLibMatch), 16u);
    const auto opDeleteVa = sig::DecodeRetailOperatorDeleteVa(
        reinterpret_cast<const uint8_t*>(*opDeleteSiteAddr),
        sig::kRetailOperatorDeleteNextOffset,
        static_cast<uint32_t>(*opDeleteSiteAddr)
    );
    const auto worldSlotVa = sig::DecodeWorldGlobalSlotVa(
        reinterpret_cast<const uint8_t*>(*pickR1SiteAddr),
        sig::kWorldPickR1NextOffset
    );
    const auto pickR1Va = sig::DecodeWorldPickR1Va(
        reinterpret_cast<const uint8_t*>(*pickR1SiteAddr),
        sig::kWorldPickR1NextOffset,
        static_cast<uint32_t>(*pickR1SiteAddr)
    );

    if (!objLibSlotVa || !playerLibSlotVa || !opDeleteVa || !worldSlotVa || !pickR1Va) {
        BW_LOG_ERROR("CaptureDev: failed to decode dynamic targets from AoB matches.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const uintptr_t textStart = reinterpret_cast<uintptr_t>(textSection->start);
    const uintptr_t textEnd = textStart + textSection->size;
    const uintptr_t dataStart = reinterpret_cast<uintptr_t>(dataSection->start);
    const uintptr_t dataEnd = dataStart + dataSection->size;
    if (textEnd < textStart || dataEnd < dataStart || dataSection->size < sizeof(void*)) {
        BW_LOG_ERROR("CaptureDev: invalid .text/.data section bounds.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }
    const uintptr_t maxDataSlot = dataEnd - sizeof(void*);
    const auto inData = [&](uint32_t va) {
        const uintptr_t a = static_cast<uintptr_t>(va);
        return a >= dataStart && a <= maxDataSlot;
    };
    const auto inText = [&](uint32_t va) {
        const uintptr_t a = static_cast<uintptr_t>(va);
        return a >= textStart && a < textEnd;
    };

    if (!inData(*objLibSlotVa) || !inData(*playerLibSlotVa) || !inData(*worldSlotVa) ||
        !inText(*opDeleteVa) || !inText(*pickR1Va)) {
        BW_LOG_ERROR(
            "CaptureDev: decoded targets out of bounds (ObjSlot=0x%08X, PlrSlot=0x%08X, "
            "WorldSlot=0x%08X, Delete=0x%08X, PickR1=0x%08X).",
            static_cast<unsigned>(*objLibSlotVa),
            static_cast<unsigned>(*playerLibSlotVa),
            static_cast<unsigned>(*worldSlotVa),
            static_cast<unsigned>(*opDeleteVa),
            static_cast<unsigned>(*pickR1Va)
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    CaptureDevBindings bindings{};
    bindings.objectLibrarySlotAddr = static_cast<uintptr_t>(*objLibSlotVa);
    bindings.playerLibrarySlotAddr = static_cast<uintptr_t>(*playerLibSlotVa);
    bindings.worldSlotAddr = static_cast<uintptr_t>(*worldSlotVa);
    bindings.createObjectFn = reinterpret_cast<ObjLibCreateObjectFn>(*createObjAddr);
    bindings.removeObjectFn = reinterpret_cast<ObjLibRemoveObjectFn>(*removeObjAddr);
    bindings.setFlagF0Fn = reinterpret_cast<ObjSetFlagF0Fn>(*setFlagF0Addr);
    bindings.checkCollisionFn = reinterpret_cast<ObjCheckCollisionFn>(*checkColAddr);
    bindings.retailOperatorDeleteFn = reinterpret_cast<RetailOperatorDeleteFn>(*opDeleteVa);
    bindings.minimapRefresh1Fn = reinterpret_cast<MinimapRefresh1Fn>(*minimap1Addr);
    bindings.minimapRefresh2Fn = reinterpret_cast<MinimapRefresh2Fn>(*minimap2Addr);
    bindings.pickR1Fn = reinterpret_cast<WorldPickR1Fn>(*pickR1Va);

    void* const target = reinterpret_cast<void*>(*handleMsgAddr);
    void* orig = nullptr;
    const MH_STATUS createSt = MH_CreateHook(
        target, reinterpret_cast<void*>(&HookedHandleMessage), &orig);
    if (createSt != MH_OK) {
        BW_LOG_ERROR("CaptureDev: MH_CreateHook(HandleMessage) failed: %d", static_cast<int>(createSt));
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_bindings = bindings;
    g_handleMessageTarget = target;
    g_origHandleMessage.store(reinterpret_cast<HandleMessageFn>(orig), std::memory_order_release);

    const int clampedKey = std::clamp(cfg.captureSpawnVehicleKey, 1, 254);
    g_spawnVehicleKey.store(clampedKey, std::memory_order_release);
    g_pendingSpawn.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_cycleMutex);
        g_vehicleCycle.Reset();
    }
    g_captureEnabled.store(true, std::memory_order_release);

    const MH_STATUS enableSt = MH_EnableHook(target);
    if (enableSt != MH_OK) {
        BW_LOG_ERROR("CaptureDev: MH_EnableHook(HandleMessage) failed: %d", static_cast<int>(enableSt));
        MH_RemoveHook(target);
        g_handleMessageTarget = nullptr;
        g_origHandleMessage.store(nullptr, std::memory_order_release);
        g_captureEnabled.store(false, std::memory_order_release);
        g_bindings = CaptureDevBindings{};
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    RegisterMissionLifecycleCallback(&OnMissionLifecycleChanged);

    BW_LOG_INFO(
        "CaptureDev: active (HandleMessage=0x%08X, SpawnKey=VK_%d, PickR1=0x%08X, WorldSlot=0x%08X, OpDelete=0x%08X).",
        static_cast<unsigned>(*handleMsgAddr),
        clampedKey,
        static_cast<unsigned>(*pickR1Va),
        static_cast<unsigned>(*worldSlotVa),
        static_cast<unsigned>(*opDeleteVa)
    );
    return true;
}

void UninstallCaptureDevPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    g_captureEnabled.store(false, std::memory_order_release);
    g_pendingSpawn.store(false, std::memory_order_release);
    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChanged);

    if (g_handleMessageTarget != nullptr) {
        MH_DisableHook(g_handleMessageTarget);
        MH_RemoveHook(g_handleMessageTarget);
        g_handleMessageTarget = nullptr;
    }
    g_origHandleMessage.store(nullptr, std::memory_order_release);
    g_lastHandleMessageHwnd.store(nullptr, std::memory_order_release);
    g_bindings = CaptureDevBindings{};

    {
        std::lock_guard<std::mutex> lock(g_cycleMutex);
        g_vehicleCycle.Reset();
    }
}

void TickCaptureDev(void* mission) {
    if (!g_installed.load(std::memory_order_acquire) ||
        !g_captureEnabled.load(std::memory_order_acquire)) {
        g_pendingSpawn.store(false, std::memory_order_release);
        return;
    }

    if (!g_pendingSpawn.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    if (!mission || !IsSafeSinglePlayerSession()) {
        return;
    }

    HWND const hwnd = ResolveForegroundGameWindow();
    if (!hwnd) {
        return;
    }

    if (!IsMissionHotkeyAllowed(mission)) {
        return;
    }

    POINT cursorPos{};
    if (!GetCursorPos(&cursorPos) || !ScreenToClient(hwnd, &cursorPos)) {
        return;
    }

    RECT clientRect{};
    if (!GetClientRect(hwnd, &clientRect)) {
        return;
    }
    const int32_t clientW = static_cast<int32_t>(clientRect.right - clientRect.left);
    const int32_t clientH = static_cast<int32_t>(clientRect.bottom - clientRect.top);

    const DesignSpace& ds = GetActiveDesignSpace();
    const float designW = (std::isfinite(ds.w) && ds.w > 0.0f) ? ds.w : kStockDesignWidth;
    const float designH = (std::isfinite(ds.h) && ds.h > 0.0f) ? ds.h : kStockDesignHeight;

    float designX = 0.0f;
    float designY = 0.0f;
    if (!ClientCursorToDesignSpace(
            static_cast<int32_t>(cursorPos.x),
            static_cast<int32_t>(cursorPos.y),
            clientW,
            clientH,
            designW,
            designH,
            designX,
            designY)) {
        return;
    }

    float worldX = 0.0f;
    float worldY = 0.0f;
    if (!SafePickGroundAtDesignPoint(g_bindings, designX, designY, worldX, worldY)) {
        BW_LOG_INFO(
            "CaptureDev: ground pick under cursor (design %.1f, %.1f) returned no terrain hit; spawn skipped.",
            static_cast<double>(designX),
            static_cast<double>(designY)
        );
        return;
    }

    CaptureVehicleEntry entry{};
    size_t currentIdx = 0u;
    {
        std::lock_guard<std::mutex> lock(g_cycleMutex);
        currentIdx = g_vehicleCycle.CurrentIndex();
        entry = g_vehicleCycle.Current();
    }

    float finalX = worldX;
    float finalY = worldY;
    float finalZ = 0.0f;
    const SpawnOutcome outcome = SafeSpawnVehicleAt(
        g_bindings,
        mission,
        entry.templateId,
        worldX,
        worldY,
        finalX,
        finalY,
        finalZ
    );

    if (outcome == SpawnOutcome::Success) {
        {
            std::lock_guard<std::mutex> lock(g_cycleMutex);
            g_vehicleCycle.RecordSpawnResult(true);
        }
        BW_LOG_INFO(
            "CaptureDev: spawned vehicle [%zu/%zu] %s (templateId=%u) at (%.2f, %.2f, z=%.2f).",
            currentIdx + 1u,
            kCaptureVehicleCount,
            entry.name,
            static_cast<unsigned>(entry.templateId),
            static_cast<double>(finalX),
            static_cast<double>(finalY),
            static_cast<double>(finalZ)
        );
    } else {
        BW_LOG_WARN(
            "CaptureDev: failed to spawn vehicle [%zu/%zu] %s (templateId=%u) at (%.2f, %.2f): %s (cycle index unchanged).",
            currentIdx + 1u,
            kCaptureVehicleCount,
            entry.name,
            static_cast<unsigned>(entry.templateId),
            static_cast<double>(worldX),
            static_cast<double>(worldY),
            SpawnOutcomeName(outcome)
        );
    }
}

} // namespace bw

#endif // BW_ENABLE_CAPTURE_AB
