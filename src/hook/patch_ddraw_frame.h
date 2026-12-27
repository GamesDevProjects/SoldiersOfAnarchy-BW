#pragma once

#include "common/bw_config.h"

#include <cstdint>

namespace bw {

// DirectDraw HRESULT constants (matching Win32 ddraw.h).
inline constexpr int32_t kDdErrSurfaceBusy = static_cast<int32_t>(0x887601AEu);
inline constexpr int32_t kDdErrSurfaceLost = static_cast<int32_t>(0x887601C2u);
inline constexpr int32_t kDdErrWasStillDrawing = static_cast<int32_t>(0x8876021Cu);
inline constexpr int32_t kDdErrNoDriverSupport = static_cast<int32_t>(0x887602B9u);

inline constexpr uint32_t kDefaultMaxConsecutiveRefusedFrames = 600;

// Returns true for transient DirectDraw frame refusal HRESULTs that should be excused
// as skipped frames (DDERR_WASSTILLDRAWING, DDERR_NODRIVERSUPPORT).
// Leaves S_OK, DDERR_SURFACELOST, DDERR_SURFACEBUSY, and all other errors untouched.
bool IsTransientRefusedFrameError(int32_t hr);

struct RefusedFrameDecision {
    int32_t resultHr = 0;
    bool suppressed = false;
    bool logFirstSuppressed = false;
    bool logCapExceeded = false;
    uint32_t consecutiveCount = 0;
};

// Stateful consecutive-failure tracker for transient DirectDraw refused frames.
// - On any SUCCEEDED(hr) (>= 0), resets the consecutive refusal counter and cap-exceeded
//   log flag, returning hr untouched.
// - On DDERR_WASSTILLDRAWING or DDERR_NODRIVERSUPPORT, suppresses to S_OK (0) while the
//   consecutive count stays within maxConsecutive. Flags logFirstSuppressed once on the
//   first suppressed frame and logCapExceeded once when the cap is exceeded, after which
//   the original hr is propagated so permanent driver failure never spins indefinitely.
// - On DDERR_SURFACELOST and other non-transient errors, passes hr through untouched
//   without altering the consecutive refusal counter.
class RefusedFrameTracker {
public:
    explicit RefusedFrameTracker(uint32_t maxConsecutive = kDefaultMaxConsecutiveRefusedFrames);

    RefusedFrameDecision Evaluate(int32_t hr);
    void Reset();

    uint32_t MaxConsecutive() const { return maxConsecutive_; }
    uint32_t ConsecutiveCount() const { return consecutiveCount_; }
    uint64_t TotalSuppressed() const { return totalSuppressed_; }

private:
    uint32_t maxConsecutive_ = kDefaultMaxConsecutiveRefusedFrames;
    uint32_t consecutiveCount_ = 0;
    uint64_t totalSuppressed_ = 0;
    bool loggedFirstSuppressed_ = false;
    bool loggedCapExceeded_ = false;
};

// Installs the MinHook on RenderFrame when cfg.fixRefusedFrames is true.
// Returns true if the hook was installed, false if disabled or resolution/hooking failed.
bool InstallDdrawFramePatch(const Config& cfg);

// Restores RenderFrame if hooked.
void UninstallDdrawFramePatch();

} // namespace bw
