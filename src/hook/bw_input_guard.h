#pragma once

#include "common/bw_config.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace bw {

// Tracks focused CEdit instances strictly as opaque pointer-sized IDs.
// Stored IDs are NEVER dereferenced in hot paths (prevents use-after-free).
class EditFocusTracker {
public:
    void OnGain(uintptr_t editId);
    void OnLoss(uintptr_t editId);
    void OnDestroy(uintptr_t editId);
    void Reset();

    bool HasFocusedEdit() const;
    size_t FocusedCount() const;

private:
    std::vector<uintptr_t> focused_;
};

// Pure context for custom mission hotkey gating (Shift camera boost, Alt loot highlight, etc.).
struct MissionHotkeyGuardContext {
    bool hasActiveMission = false;
    bool missionInputAllowed = false;
    bool modalUiOpen = false;
    bool anyEditFocused = false;
};

// Pure predicate deciding whether a custom mission hotkey may trigger.
bool ShouldAllowMissionHotkey(const MissionHotkeyGuardContext& ctx);

// Lock-free query returning true while any retail CEdit control currently holds text focus.
bool IsAnyEditFocused();

// Reusable mission/modal/edit hotkey guard.
// When `mission` is nullptr, queries GetActiveMission().
// Returns true only when an active mission exists, no CEdit has text focus,
// retail MissionInputAllowed(mission) is true, and no modal UI is open.
bool IsMissionHotkeyAllowed(void* mission = nullptr);

// Returns true when an active mission has a modal UI dialog open (e.g. Esc / Options / Save).
// Returns false safely when UiModalQuery is unresolved or mission is null.
bool IsMissionModalUiOpen(void* mission = nullptr);

// Installs verified RU+EN hooks on CEdit::FocusGain, CEdit::FocusLoss, and CEdit::~CEdit,
// and resolves MissionInputAllowed + UiModalQuery for shared hotkey gating.
bool InstallInputGuardPatch(const Config& cfg);

// Removes CEdit hooks and resets tracked focus state.
void UninstallInputGuardPatch();

} // namespace bw
