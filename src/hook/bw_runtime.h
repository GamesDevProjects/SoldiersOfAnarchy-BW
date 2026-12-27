#pragma once

#include "common/bw_config.h"
#include "hook/bw_build_info.h"

namespace bw {

class Runtime {
public:
    // Called synchronously on the main thread right before WinMainCRTStartup finishes
    // (after the OS loader lock is released).
    static void Initialize();

    // Called during DLL_PROCESS_DETACH.
    static void Shutdown();

    static const Config& GetConfig();
    static const BuildInfo& GetBuildInfo();
};

} // namespace bw
