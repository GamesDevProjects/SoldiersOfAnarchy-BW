#pragma once

#include "common/bw_config.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace bw {

// Returns true if the path's basename is "tracefile.log" (case-insensitive).
bool IsTraceLogPath(std::string_view path);

// Builds the sibling backup path ("tracefile.prev.log") preserving any directory prefix.
std::string BuildPrevLogPath(std::string_view logPath);

// Filter predicate for KERNEL32!CreateFileA interception of tracefile.log creation.
bool ShouldInterceptTraceLogCreate(
    const char* fileName,
    uint32_t desiredAccess,
    uint32_t shareMode,
    uint32_t creationDisposition
);

// Installs the host EXE IAT hook on KERNEL32!CreateFileA when cfg.liveLog is true.
// Returns true if the hook was installed, false if disabled or patching failed.
bool InstallLiveLogPatch(const Config& cfg);

// Restores the original KERNEL32!CreateFileA IAT slot if installed.
void UninstallLiveLogPatch();

} // namespace bw
