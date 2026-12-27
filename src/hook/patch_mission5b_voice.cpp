#include "hook/patch_mission5b_voice.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"

#include <MinHook.h>
#include <windows.h>

#include <atomic>

namespace bw {

namespace {

using ResourceResolvePathFn = const char*(__thiscall*)(void* self, const char* filename);

constexpr std::string_view kBrokenMission5bBasename = "mis5b_Weingut_Dialog_A_008_fem.mp3";
constexpr std::string_view kFixedMission5bBasename = "mis5b_weingut_dialog_A_008 fem.mp3";

std::atomic<bool> g_installed{false};
std::atomic<bool> g_fixMission5bVoiceEnabled{false};
std::atomic<bool> g_loggedFallbackHit{false};

void* g_resourceResolvePathTarget = nullptr;
std::atomic<ResourceResolvePathFn> g_origResourceResolvePath{nullptr};

thread_local bool t_inMission5bVoiceFallback = false;

constexpr char AsciiLower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (AsciiLower(a[i]) != AsciiLower(b[i])) {
            return false;
        }
    }
    return true;
}

const char* InvokeOrigResourceResolvePath(void* self, const char* filename, void* ctx) {
    auto* origPtr = static_cast<ResourceResolvePathFn*>(ctx);
    return (*origPtr)(self, filename);
}

const char* __fastcall HookedResourceResolvePath(
    void* self,
    void* /*edx*/,
    const char* filename
) {
    ResourceResolvePathFn orig = g_origResourceResolvePath.load(std::memory_order_acquire);
    if (!orig) {
        return nullptr;
    }

    // Fast path: always call retail resolver first; return immediately on hit or null filename.
    const char* const direct = orig(self, filename);
    if (direct != nullptr || filename == nullptr) {
        return direct;
    }

    if (!g_fixMission5bVoiceEnabled.load(std::memory_order_acquire)) {
        return nullptr;
    }

    std::string resolvedAlias;
    const char* const retried = TryMission5bVoiceFallback(
        self,
        filename,
        &InvokeOrigResourceResolvePath,
        &orig,
        &resolvedAlias
    );
    if (retried != nullptr) {
        bool expected = false;
        if (g_loggedFallbackHit.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            BW_LOG_INFO(
                "Mission5bVoice: remapped '%s' -> '%s'.",
                filename,
                resolvedAlias.c_str()
            );
        }
    }
    return retried;
}

} // namespace

bool TryBuildMission5bVoiceAlias(std::string_view input, std::string& outAlias) {
    if (input.empty()) {
        return false;
    }

    const size_t sep = input.find_last_of("/\\");
    const std::string_view prefix =
        (sep == std::string_view::npos) ? std::string_view{} : input.substr(0, sep + 1);
    const std::string_view base =
        (sep == std::string_view::npos) ? input : input.substr(sep + 1);

    if (!EqualsIgnoreCaseAscii(base, kBrokenMission5bBasename)) {
        return false;
    }

    outAlias.clear();
    outAlias.reserve(prefix.size() + kFixedMission5bBasename.size());
    outAlias.append(prefix);
    outAlias.append(kFixedMission5bBasename);
    return true;
}

const char* TryMission5bVoiceFallback(
    void* self,
    const char* filename,
    ResourceResolvePathLookupFn lookup,
    void* ctx,
    std::string* resolvedAliasOut
) {
    if (!filename || !lookup) {
        return nullptr;
    }

    if (t_inMission5bVoiceFallback) {
        return nullptr;
    }

    std::string alias;
    if (!TryBuildMission5bVoiceAlias(filename, alias)) {
        return nullptr;
    }

    struct ScopedReentrancyGuard {
        bool& flag;
        explicit ScopedReentrancyGuard(bool& f) : flag(f) { flag = true; }
        ~ScopedReentrancyGuard() { flag = false; }
    } guard(t_inMission5bVoiceFallback);

    const char* const hit = lookup(self, alias.c_str(), ctx);
    if (hit != nullptr && resolvedAliasOut != nullptr) {
        *resolvedAliasOut = std::move(alias);
    }
    return hit;
}

bool InstallMission5bVoicePatch(const Config& cfg) {
    if (!cfg.enabled) {
        return false;
    }
    if (!cfg.fixMission5bVoice) {
        BW_LOG_INFO("Mission5bVoice: disabled via soa_bw.ini ([QoL] FixMission5bVoice=0).");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto resolvePathAddr = ScanModuleSectionUnique(
        exeBase,
        sig::kResourceResolvePath.section,
        sig::kResourceResolvePath.pattern
    );
    if (!resolvePathAddr) {
        BW_LOG_WARN("Mission5bVoice: failed to resolve RESOURCE_RESOLVE_PATH signature.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_loggedFallbackHit.store(false, std::memory_order_release);
    g_fixMission5bVoiceEnabled.store(true, std::memory_order_release);

    void* const target = reinterpret_cast<void*>(*resolvePathAddr);
    void* origResolvePath = nullptr;
    const MH_STATUS createSt = MH_CreateHook(
        target,
        reinterpret_cast<void*>(&HookedResourceResolvePath),
        &origResolvePath
    );
    if (createSt != MH_OK) {
        BW_LOG_ERROR(
            "Mission5bVoice: MH_CreateHook(RESOURCE_RESOLVE_PATH) failed: %d",
            static_cast<int>(createSt)
        );
        UninstallMission5bVoicePatch();
        return false;
    }

    g_resourceResolvePathTarget = target;
    g_origResourceResolvePath.store(
        reinterpret_cast<ResourceResolvePathFn>(origResolvePath),
        std::memory_order_release
    );

    const MH_STATUS enableSt = MH_EnableHook(target);
    if (enableSt != MH_OK) {
        BW_LOG_ERROR(
            "Mission5bVoice: MH_EnableHook(RESOURCE_RESOLVE_PATH) failed: %d",
            static_cast<int>(enableSt)
        );
        UninstallMission5bVoicePatch();
        return false;
    }

    BW_LOG_INFO(
        "Mission5bVoice: RESOURCE_RESOLVE_PATH hook installed (addr=0x%08X).",
        static_cast<unsigned>(*resolvePathAddr)
    );
    return true;
}

void UninstallMission5bVoicePatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    if (g_resourceResolvePathTarget) {
        MH_DisableHook(g_resourceResolvePathTarget);
        MH_RemoveHook(g_resourceResolvePathTarget);
        g_resourceResolvePathTarget = nullptr;
    }
    g_origResourceResolvePath.store(nullptr, std::memory_order_release);
    g_fixMission5bVoiceEnabled.store(false, std::memory_order_release);
    g_loggedFallbackHit.store(false, std::memory_order_release);
}

} // namespace bw
