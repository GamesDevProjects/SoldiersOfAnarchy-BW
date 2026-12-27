#include "hook/patch_skip_intro.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"

#include <MinHook.h>
#include <intrin.h>
#include <windows.h>

#include <atomic>

#pragma intrinsic(_ReturnAddress)

namespace bw {

namespace {

using OptionGetterFn = int(__thiscall*)(void* self, int optionId);

std::atomic<bool> g_installed{false};
std::atomic<bool> g_skipIntroEnabled{false};
std::atomic<uintptr_t> g_introCheckReturnAddr{0};
std::atomic<bool> g_loggedSkipIntro{false};

void* g_optionGetterTarget = nullptr;
std::atomic<OptionGetterFn> g_origOptionGetter{nullptr};

int __fastcall HookedOptionGetter(void* self, void* /*edx*/, int optionId) {
    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (ShouldSkipIntroOption(
            g_skipIntroEnabled.load(std::memory_order_acquire),
            optionId,
            retAddr,
            g_introCheckReturnAddr.load(std::memory_order_acquire))) {
        if (!g_loggedSkipIntro.exchange(true, std::memory_order_relaxed)) {
            BW_LOG_INFO(
                "SkipIntro: overriding opt_intro (optionId=%d) to 0 at ret=0x%08X.",
                optionId,
                static_cast<unsigned>(retAddr)
            );
        }
        return 0;
    }

    OptionGetterFn orig = g_origOptionGetter.load(std::memory_order_acquire);
    if (!orig) {
        return 0;
    }
    return orig(self, optionId);
}

} // namespace

bool ShouldSkipIntroOption(
    bool skipIntroEnabled,
    int optionId,
    uintptr_t returnAddress,
    uintptr_t expectedIntroCheckReturnAddress
) {
    if (!skipIntroEnabled) return false;
    if (optionId != kOptionIdIntro) return false;
    if (expectedIntroCheckReturnAddress == 0) return false;
    return returnAddress == expectedIntroCheckReturnAddress;
}

bool InstallSkipIntroPatch(const Config& cfg) {
    if (!cfg.skipIntro) {
        BW_LOG_INFO("SkipIntro: disabled via soa_bw.ini ([QoL] SkipIntro=0).");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto optionGetterAddr =
        ScanModuleSectionUnique(exeBase, sig::kOptionGetter.section, sig::kOptionGetter.pattern);
    const auto introCheckAddr =
        ScanModuleSectionUnique(exeBase, sig::kIntroCheck.section, sig::kIntroCheck.pattern);

    if (!optionGetterAddr || !introCheckAddr) {
        BW_LOG_WARN(
            "SkipIntro: failed to resolve required signatures (OPTION_GETTER=%d, INTRO_CHECK=%d).",
            optionGetterAddr.has_value() ? 1 : 0,
            introCheckAddr.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const uintptr_t introReturnAddr = *introCheckAddr + sig::kIntroCheckReturnOffset;
    g_skipIntroEnabled.store(true, std::memory_order_release);
    g_introCheckReturnAddr.store(introReturnAddr, std::memory_order_release);
    g_loggedSkipIntro.store(false, std::memory_order_release);

    void* const target = reinterpret_cast<void*>(*optionGetterAddr);
    void* origOptionGetter = nullptr;
    const MH_STATUS createSt = MH_CreateHook(
        target,
        reinterpret_cast<void*>(&HookedOptionGetter),
        &origOptionGetter
    );
    if (createSt != MH_OK) {
        BW_LOG_ERROR("SkipIntro: MH_CreateHook(OptionGetter) failed: %d", static_cast<int>(createSt));
        UninstallSkipIntroPatch();
        return false;
    }

    g_optionGetterTarget = target;
    g_origOptionGetter.store(reinterpret_cast<OptionGetterFn>(origOptionGetter), std::memory_order_release);

    const MH_STATUS enableSt = MH_EnableHook(target);
    if (enableSt != MH_OK) {
        BW_LOG_ERROR("SkipIntro: MH_EnableHook(OptionGetter) failed: %d", static_cast<int>(enableSt));
        UninstallSkipIntroPatch();
        return false;
    }

    BW_LOG_INFO(
        "SkipIntro: OptionGetter hook installed (addr=0x%08X, introRet=0x%08X).",
        static_cast<unsigned>(*optionGetterAddr),
        static_cast<unsigned>(introReturnAddr)
    );
    return true;
}

void UninstallSkipIntroPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    if (g_optionGetterTarget) {
        MH_DisableHook(g_optionGetterTarget);
        MH_RemoveHook(g_optionGetterTarget);
        g_optionGetterTarget = nullptr;
    }
    g_origOptionGetter.store(nullptr, std::memory_order_release);
    g_skipIntroEnabled.store(false, std::memory_order_release);
    g_introCheckReturnAddr.store(0, std::memory_order_release);
    g_loggedSkipIntro.store(false, std::memory_order_release);
}

} // namespace bw
