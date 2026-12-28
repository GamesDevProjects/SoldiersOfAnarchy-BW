#include "hook/bw_input_guard.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_runtime.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

namespace bw {

namespace {

using EditVoidFn = void(__thiscall*)(void* self);
using MissionInputAllowedFn = bool(__thiscall*)(void* mission);
using UiModalQueryFn = bool(__thiscall*)(void* uiContainer);

// Verified CY2KMission offsets (identical in RU & EN v1.1.2.178).
constexpr size_t kGuardMissionChatInputOffset = 0x260;
constexpr size_t kGuardMissionBlockingInputOffset = 0x268;
constexpr size_t kGuardMissionUiContainerOffset = 0x270;

std::atomic<bool> g_installed{false};
std::atomic<bool> g_anyEditFocused{false};

std::mutex g_trackerMutex;
EditFocusTracker g_tracker;

void* g_editFocusGainTarget = nullptr;
void* g_editFocusLossTarget = nullptr;
void* g_editDestructorTarget = nullptr;

std::atomic<EditVoidFn> g_origEditFocusGain{nullptr};
std::atomic<EditVoidFn> g_origEditFocusLoss{nullptr};
std::atomic<EditVoidFn> g_origEditDestructor{nullptr};

std::atomic<MissionInputAllowedFn> g_missionInputAllowed{nullptr};
std::atomic<UiModalQueryFn> g_uiModalQuery{nullptr};

template <typename T>
T ReadPtrField(const void* base, size_t offset) {
    T val{};
    std::memcpy(&val, static_cast<const uint8_t*>(base) + offset, sizeof(T));
    return val;
}

void RecordEditGain(void* self) {
    const uintptr_t id = reinterpret_cast<uintptr_t>(self);
    std::lock_guard<std::mutex> lock(g_trackerMutex);
    g_tracker.OnGain(id);
    g_anyEditFocused.store(g_tracker.HasFocusedEdit(), std::memory_order_release);
}

void RecordEditLoss(void* self) {
    const uintptr_t id = reinterpret_cast<uintptr_t>(self);
    std::lock_guard<std::mutex> lock(g_trackerMutex);
    g_tracker.OnLoss(id);
    g_anyEditFocused.store(g_tracker.HasFocusedEdit(), std::memory_order_release);
}

void RecordEditDestroy(void* self) {
    const uintptr_t id = reinterpret_cast<uintptr_t>(self);
    std::lock_guard<std::mutex> lock(g_trackerMutex);
    g_tracker.OnDestroy(id);
    g_anyEditFocused.store(g_tracker.HasFocusedEdit(), std::memory_order_release);
}

void __fastcall HookedEditFocusGain(void* self, void* /*edx*/) {
    // Register focus gain before invoking original so any reentrant FocusLoss or Destructor
    // triggered by retail parent/notification callbacks wins cleanly.
    RecordEditGain(self);
    EditVoidFn orig = g_origEditFocusGain.load(std::memory_order_acquire);
    if (orig) {
        orig(self);
    }
}

void __fastcall HookedEditFocusLoss(void* self, void* /*edx*/) {
    RecordEditLoss(self);
    EditVoidFn orig = g_origEditFocusLoss.load(std::memory_order_acquire);
    if (orig) {
        orig(self);
    }
}

void __fastcall HookedEditDestructor(void* self, void* /*edx*/) {
    RecordEditDestroy(self);
    EditVoidFn orig = g_origEditDestructor.load(std::memory_order_acquire);
    if (orig) {
        orig(self);
    }
}

} // namespace

void EditFocusTracker::OnGain(uintptr_t editId) {
    if (editId == 0) {
        return;
    }
    if (std::find(focused_.begin(), focused_.end(), editId) == focused_.end()) {
        focused_.push_back(editId);
    }
}

void EditFocusTracker::OnLoss(uintptr_t editId) {
    if (editId == 0) {
        return;
    }
    focused_.erase(std::remove(focused_.begin(), focused_.end(), editId), focused_.end());
}

void EditFocusTracker::OnDestroy(uintptr_t editId) {
    OnLoss(editId);
}

void EditFocusTracker::Reset() {
    focused_.clear();
}

bool EditFocusTracker::HasFocusedEdit() const {
    return !focused_.empty();
}

size_t EditFocusTracker::FocusedCount() const {
    return focused_.size();
}

bool ShouldAllowMissionHotkey(const MissionHotkeyGuardContext& ctx) {
    if (!ctx.hasActiveMission) {
        return false;
    }
    if (ctx.anyEditFocused) {
        return false;
    }
    if (!ctx.missionInputAllowed || ctx.modalUiOpen) {
        return false;
    }
    return true;
}

bool IsAnyEditFocused() {
    return g_anyEditFocused.load(std::memory_order_acquire);
}

bool IsMissionHotkeyAllowed(void* mission) {
    const bool editFocused = IsAnyEditFocused();
    if (editFocused) {
        return false;
    }

    void* const activeMission = mission ? mission : GetActiveMission();
    if (!activeMission) {
        return false;
    }

    // Null-safety guard before calling stock MissionInputAllowed(mission),
    // which dereferences *(mission + 0x260) and *(mission + 0x268) unconditionally.
    if (ReadPtrField<void*>(activeMission, kGuardMissionChatInputOffset) == nullptr ||
        ReadPtrField<void*>(activeMission, kGuardMissionBlockingInputOffset) == nullptr) {
        return false;
    }

    MissionInputAllowedFn inputAllowedFn = g_missionInputAllowed.load(std::memory_order_acquire);
    UiModalQueryFn uiModalQueryFn = g_uiModalQuery.load(std::memory_order_acquire);
    if (!inputAllowedFn || !uiModalQueryFn) {
        return false;
    }

    const bool missionInputAllowed = inputAllowedFn(activeMission);
    if (!missionInputAllowed) {
        return false;
    }

    void* const uiContainer = ReadPtrField<void*>(activeMission, kGuardMissionUiContainerOffset);
    if (!uiContainer) {
        return false;
    }

    const bool modalUiOpen = uiModalQueryFn(uiContainer);

    MissionHotkeyGuardContext ctx{};
    ctx.hasActiveMission = true;
    ctx.missionInputAllowed = missionInputAllowed;
    ctx.modalUiOpen = modalUiOpen;
    ctx.anyEditFocused = editFocused;
    return ShouldAllowMissionHotkey(ctx);
}

bool IsMissionModalUiOpen(void* mission) {
    void* const activeMission = mission ? mission : GetActiveMission();
    if (!activeMission) {
        return false;
    }
    UiModalQueryFn uiModalQueryFn = g_uiModalQuery.load(std::memory_order_acquire);
    if (!uiModalQueryFn) {
        return false;
    }
    void* const uiContainer = ReadPtrField<void*>(activeMission, kGuardMissionUiContainerOffset);
    if (!uiContainer) {
        return false;
    }
    return uiModalQueryFn(uiContainer);
}

bool InstallInputGuardPatch(const Config& cfg) {
    if (!cfg.enabled) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto gainAddr =
        ScanModuleSectionUnique(exeBase, sig::kEditFocusGain.section, sig::kEditFocusGain.pattern);
    const auto lossAddr =
        ScanModuleSectionUnique(exeBase, sig::kEditFocusLoss.section, sig::kEditFocusLoss.pattern);
    const auto dtorAddr =
        ScanModuleSectionUnique(exeBase, sig::kEditDestructor.section, sig::kEditDestructor.pattern);
    const auto inputAllowedAddr = ScanModuleSectionUnique(
        exeBase, sig::kMissionInputAllowed.section, sig::kMissionInputAllowed.pattern);
    const auto uiModalAddr =
        ScanModuleSectionUnique(exeBase, sig::kUiModalQuery.section, sig::kUiModalQuery.pattern);

    if (!gainAddr || !lossAddr || !dtorAddr || !inputAllowedAddr || !uiModalAddr) {
        BW_LOG_WARN(
            "InputGuard: failed to resolve required signatures (GAIN=%d, LOSS=%d, DTOR=%d, INPUT=%d, MODAL=%d).",
            gainAddr.has_value() ? 1 : 0,
            lossAddr.has_value() ? 1 : 0,
            dtorAddr.has_value() ? 1 : 0,
            inputAllowedAddr.has_value() ? 1 : 0,
            uiModalAddr.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_trackerMutex);
        g_tracker.Reset();
        g_anyEditFocused.store(false, std::memory_order_release);
    }

    g_missionInputAllowed.store(
        reinterpret_cast<MissionInputAllowedFn>(*inputAllowedAddr),
        std::memory_order_release
    );
    g_uiModalQuery.store(
        reinterpret_cast<UiModalQueryFn>(*uiModalAddr),
        std::memory_order_release
    );

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("InputGuard: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("InputGuard: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            return false;
        }
        return true;
    };

    if (!installOne(*gainAddr, reinterpret_cast<void*>(&HookedEditFocusGain), g_editFocusGainTarget, g_origEditFocusGain, "CEdit::FocusGain") ||
        !installOne(*lossAddr, reinterpret_cast<void*>(&HookedEditFocusLoss), g_editFocusLossTarget, g_origEditFocusLoss, "CEdit::FocusLoss") ||
        !installOne(*dtorAddr, reinterpret_cast<void*>(&HookedEditDestructor), g_editDestructorTarget, g_origEditDestructor, "CEdit::~CEdit")) {
        UninstallInputGuardPatch();
        return false;
    }

    BW_LOG_INFO(
        "InputGuard: CEdit focus hooks installed (Gain=0x%08X, Loss=0x%08X, Dtor=0x%08X).",
        static_cast<unsigned>(*gainAddr),
        static_cast<unsigned>(*lossAddr),
        static_cast<unsigned>(*dtorAddr)
    );
    return true;
}

void UninstallInputGuardPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_editDestructorTarget, g_origEditDestructor);
    removeOne(g_editFocusLossTarget, g_origEditFocusLoss);
    removeOne(g_editFocusGainTarget, g_origEditFocusGain);

    {
        std::lock_guard<std::mutex> lock(g_trackerMutex);
        g_tracker.Reset();
        g_anyEditFocused.store(false, std::memory_order_release);
    }

    g_missionInputAllowed.store(nullptr, std::memory_order_release);
    g_uiModalQuery.store(nullptr, std::memory_order_release);
}

} // namespace bw
