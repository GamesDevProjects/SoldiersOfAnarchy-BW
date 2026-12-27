#pragma once

#include "common/bw_config.h"

#include <cstdint>

namespace bw {

// Retail engine option id for opt_intro (identical in RU & EN v1.1.2.178).
inline constexpr int kOptionIdIntro = 9;

// Returns true when OptionGetter should return 0 to take the engine's native intro skip
// branch directly to the main menu (scoped strictly to optionId == 9 at INTRO_CHECK + 0x09).
bool ShouldSkipIntroOption(
    bool skipIntroEnabled,
    int optionId,
    uintptr_t returnAddress,
    uintptr_t expectedIntroCheckReturnAddress
);

// Installs the MinHook on OptionGetter when cfg.skipIntro is true.
// Returns true if the hook was installed, false if disabled or resolution/hooking failed.
bool InstallSkipIntroPatch(const Config& cfg);

// Restores OptionGetter if hooked.
void UninstallSkipIntroPatch();

} // namespace bw
