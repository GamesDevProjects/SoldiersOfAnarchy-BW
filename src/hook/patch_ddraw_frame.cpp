#include "hook/patch_ddraw_frame.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <limits>
#include <mutex>

namespace bw {

namespace {

using RenderFrameFn = HRESULT(__thiscall*)(void* self, int present);

std::atomic<bool> g_installed{false};
void* g_renderFrameTarget = nullptr;
std::atomic<RenderFrameFn> g_origRenderFrame{nullptr};

std::mutex g_trackerMutex;
RefusedFrameTracker g_tracker{kDefaultMaxConsecutiveRefusedFrames};

HRESULT __fastcall HookedRenderFrame(void* self, void* /*edx*/, int present) {
    RenderFrameFn orig = g_origRenderFrame.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    const HRESULT hr = orig(self, present);

    RefusedFrameDecision decision{};
    uint32_t maxCap = kDefaultMaxConsecutiveRefusedFrames;
    {
        std::lock_guard<std::mutex> lock(g_trackerMutex);
        decision = g_tracker.Evaluate(static_cast<int32_t>(hr));
        maxCap = g_tracker.MaxConsecutive();
    }

    if (decision.logFirstSuppressed) {
        BW_LOG_WARN(
            "DdrawFrame: suppressed transient DirectDraw refusal hr=0x%08X (cap=%u consecutive frames).",
            static_cast<unsigned>(static_cast<uint32_t>(hr)),
            static_cast<unsigned>(maxCap)
        );
    } else if (decision.logCapExceeded) {
        BW_LOG_ERROR(
            "DdrawFrame: consecutive transient DirectDraw refusals exceeded cap (%u frames, last hr=0x%08X); propagating error.",
            static_cast<unsigned>(maxCap),
            static_cast<unsigned>(static_cast<uint32_t>(hr))
        );
    }

    return static_cast<HRESULT>(decision.resultHr);
}

} // namespace

bool IsTransientRefusedFrameError(int32_t hr) {
    return hr == kDdErrWasStillDrawing || hr == kDdErrNoDriverSupport;
}

RefusedFrameTracker::RefusedFrameTracker(uint32_t maxConsecutive)
    : maxConsecutive_(maxConsecutive) {}

RefusedFrameDecision RefusedFrameTracker::Evaluate(int32_t hr) {
    RefusedFrameDecision decision{};
    decision.resultHr = hr;

    if (hr >= 0) {
        consecutiveCount_ = 0;
        loggedCapExceeded_ = false;
        decision.consecutiveCount = 0;
        return decision;
    }

    if (!IsTransientRefusedFrameError(hr)) {
        decision.consecutiveCount = consecutiveCount_;
        return decision;
    }

    if (consecutiveCount_ < maxConsecutive_) {
        ++consecutiveCount_;
        ++totalSuppressed_;
        decision.resultHr = 0; // S_OK
        decision.suppressed = true;
        decision.consecutiveCount = consecutiveCount_;
        if (!loggedFirstSuppressed_) {
            loggedFirstSuppressed_ = true;
            decision.logFirstSuppressed = true;
        }
        return decision;
    }

    if (consecutiveCount_ < std::numeric_limits<uint32_t>::max()) {
        ++consecutiveCount_;
    }
    decision.consecutiveCount = consecutiveCount_;
    if (!loggedCapExceeded_) {
        loggedCapExceeded_ = true;
        decision.logCapExceeded = true;
    }
    return decision;
}

void RefusedFrameTracker::Reset() {
    consecutiveCount_ = 0;
    totalSuppressed_ = 0;
    loggedFirstSuppressed_ = false;
    loggedCapExceeded_ = false;
}

bool InstallDdrawFramePatch(const Config& cfg) {
    if (!cfg.fixRefusedFrames) {
        BW_LOG_INFO("DdrawFrame: disabled via soa_bw.ini ([Display] FixRefusedFrames=0).");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto renderFrameAddr =
        ScanModuleSectionUnique(exeBase, sig::kRenderFrame.section, sig::kRenderFrame.pattern);
    if (!renderFrameAddr) {
        BW_LOG_WARN("DdrawFrame: failed to resolve RENDER_FRAME signature.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_trackerMutex);
        g_tracker.Reset();
    }

    void* const target = reinterpret_cast<void*>(*renderFrameAddr);
    void* origRenderFrame = nullptr;
    const MH_STATUS createSt = MH_CreateHook(
        target,
        reinterpret_cast<void*>(&HookedRenderFrame),
        &origRenderFrame
    );
    if (createSt != MH_OK) {
        BW_LOG_ERROR("DdrawFrame: MH_CreateHook(RenderFrame) failed: %d", static_cast<int>(createSt));
        UninstallDdrawFramePatch();
        return false;
    }

    g_renderFrameTarget = target;
    g_origRenderFrame.store(reinterpret_cast<RenderFrameFn>(origRenderFrame), std::memory_order_release);

    const MH_STATUS enableSt = MH_EnableHook(target);
    if (enableSt != MH_OK) {
        BW_LOG_ERROR("DdrawFrame: MH_EnableHook(RenderFrame) failed: %d", static_cast<int>(enableSt));
        UninstallDdrawFramePatch();
        return false;
    }

    BW_LOG_INFO(
        "DdrawFrame: RenderFrame hook installed (addr=0x%08X, cap=%u).",
        static_cast<unsigned>(*renderFrameAddr),
        static_cast<unsigned>(kDefaultMaxConsecutiveRefusedFrames)
    );
    return true;
}

void UninstallDdrawFramePatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    if (g_renderFrameTarget) {
        MH_DisableHook(g_renderFrameTarget);
        MH_RemoveHook(g_renderFrameTarget);
        g_renderFrameTarget = nullptr;
    }
    g_origRenderFrame.store(nullptr, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(g_trackerMutex);
        g_tracker.Reset();
    }
}

} // namespace bw
