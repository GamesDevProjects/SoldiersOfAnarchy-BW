#pragma once

#include "common/bw_config.h"

#include <string>
#include <string_view>

namespace bw {

using ResourceResolvePathLookupFn = const char* (*)(void* self, const char* filename, void* ctx);

// Checks whether the basename after the last '/' or '\\' (if any) matches
// "mis5b_Weingut_Dialog_A_008_fem.mp3" ASCII case-insensitively.
// When matched, writes "<originalPrefix>mis5b_weingut_dialog_A_008 fem.mp3"
// to outAlias and returns true.
// For all other paths (including Mission 3 "mis3_sklaven_dialog_009.mp3",
// already-spaced names, and empty strings), returns false without modifying outAlias.
bool TryBuildMission5bVoiceAlias(std::string_view input, std::string& outAlias);

// Miss-only fallback orchestration for RESOURCE_RESOLVE_PATH (0x656230).
// Retries lookup with the Mission 5b alias when filename matches and returns
// the resolver's pointer directly (owned by retail's shared buffer, never freed).
// Guarded by a thread-local reentrancy flag so nested calls never recurse.
const char* TryMission5bVoiceFallback(
    void* self,
    const char* filename,
    ResourceResolvePathLookupFn lookup,
    void* ctx,
    std::string* resolvedAliasOut = nullptr
);

// Installs the MinHook on RESOURCE_RESOLVE_PATH (0x656230) when cfg.fixMission5bVoice
// is enabled (independent of cfg.fixMissingSounds).
// Returns true if the hook was installed, false if disabled or resolution/hooking failed.
bool InstallMission5bVoicePatch(const Config& cfg);

// Restores RESOURCE_RESOLVE_PATH if hooked.
void UninstallMission5bVoicePatch();

} // namespace bw
