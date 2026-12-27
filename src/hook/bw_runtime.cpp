#include "hook/bw_runtime.h"

#include "common/bw_logger.h"
#include "hook/patch_ddraw_frame.h"
#include "hook/patch_live_log.h"
#include "hook/patch_missing_sounds.h"
#include "hook/patch_skip_intro.h"
#include "hook/patch_window_focus.h"

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <string>

namespace bw {

namespace {

std::atomic<bool> g_initialized{false};
Config g_config{};
BuildInfo g_buildInfo{};

std::wstring GetExecutableDirectory() {
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L".";
    std::wstring s(path, len);
    const auto slash = s.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? s.substr(0, slash) : L".";
}

} // namespace

void Runtime::Initialize() {
    bool expected = false;
    if (!g_initialized.compare_exchange_strong(expected, true)) {
        return;
    }

    const std::wstring exeDir = GetExecutableDirectory();
    Logger::Init(exeDir + L"\\soa_bw.log");
    g_config = LoadConfig(exeDir + L"\\soa_bw.ini");
    g_buildInfo = DetectCurrentBuild();

    BW_LOG_INFO("Soldiers of Anarchy: Basov Works v0.1.0 initialized");
    BW_LOG_INFO(
        "Detected build: %s (ImageBase=0x%08X, EntryRVA=0x%08X, ImageSize=0x%08X, TimeStamp=0x%08X)",
        BuildName(g_buildInfo.build),
        static_cast<unsigned>(g_buildInfo.imageBase),
        g_buildInfo.entryPointRva,
        g_buildInfo.imageSize,
        g_buildInfo.timeDateStamp
    );

    if (!g_config.enabled) {
        BW_LOG_INFO("Disabled via soa_bw.ini ([General] Enabled=0); no hooks installed.");
        return;
    }

    if (g_buildInfo.build == GameBuild::Unknown) {
        BW_LOG_WARN("Unrecognized executable build; skipping binary hooks for safety.");
        return;
    }

    const MH_STATUS mh = MH_Initialize();
    if (mh != MH_OK) {
        BW_LOG_ERROR("MH_Initialize failed: %d", static_cast<int>(mh));
        return;
    }

    InstallLiveLogPatch(g_config);
    InstallWindowFocusPatch(g_config);
    InstallDdrawFramePatch(g_config);
    InstallSkipIntroPatch(g_config);
    InstallMissingSoundsPatch(g_config);

    BW_LOG_INFO("MinHook ready; runtime patch modules active.");
}

void Runtime::Shutdown() {
    if (!g_initialized.exchange(false)) {
        return;
    }
    UninstallMissingSoundsPatch();
    UninstallSkipIntroPatch();
    UninstallDdrawFramePatch();
    UninstallWindowFocusPatch();
    UninstallLiveLogPatch();
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
    BW_LOG_INFO("Soldiers of Anarchy: Basov Works shutdown complete.");
    Logger::Shutdown();
}

const Config& Runtime::GetConfig() {
    return g_config;
}

const BuildInfo& Runtime::GetBuildInfo() {
    return g_buildInfo;
}

} // namespace bw
