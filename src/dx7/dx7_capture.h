#pragma once

#include "dx7/dx7_config.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct ID3D11Texture2D;

namespace bw::dx7 {

class D3D11Backend;

struct CaptureStats {
    uint64_t screenshotsQueued = 0;
    uint64_t screenshotsWritten = 0;
    uint64_t screenshotsFailed = 0;
    uint64_t screenshotsDropped = 0;
    uint64_t dualPassCaptures = 0;
};

// Encodes tightly-packed RGBA8 pixels into a lossless PNG via Windows WIC.
// Preserves all 4 channels (R, G, B, A). Safe to call from any thread.
bool WriteRgba8PngWic(
    const std::wstring& filePath,
    const uint8_t* rgba8,
    uint32_t width,
    uint32_t height
);

// Decodes a PNG file into tightly-packed RGBA8 pixels via Windows WIC.
// Safe to call from any thread (used by unit tests and verification helpers).
bool ReadPngToRgba8Wic(
    const std::wstring& filePath,
    std::vector<uint8_t>& outRgba8,
    uint32_t& outWidth,
    uint32_t& outHeight
);

// Manages [Capture] hotkeys (F9 live Vanilla preview, F10 dual-pass PNG screenshot,
// F11 video recording toggle hook) and asynchronous background WIC PNG writing.
class Dx7CaptureController final {
public:
    Dx7CaptureController() = default;
    ~Dx7CaptureController();

    Dx7CaptureController(const Dx7CaptureController&) = delete;
    Dx7CaptureController& operator=(const Dx7CaptureController&) = delete;

    // Polls edge-triggered hotkeys once per frame ONLY when cfg.enabled is true
    // and the current foreground window belongs to this process.
    void PollHotkeys(const Dx7CaptureConfig& cfg) noexcept;

    bool IsLiveVanillaPreview(const Dx7CaptureConfig& cfg) const noexcept;
    bool IsVideoRecording(const Dx7CaptureConfig& cfg) const noexcept;
    bool HasPendingDualPassCapture(const Dx7CaptureConfig& cfg) const noexcept;

    // Programmatic state/trigger helpers (for hotkeys, future video encoder, and unit tests).
    void SetLiveVanillaPreview(bool enabled) noexcept;
    void RequestScreenshot() noexcept;
    void SetVideoRecordingForTest(bool active) noexcept;

    // Consumes pending screenshot / active video frame demand at WorldEnd.
    // Returns true when dual-pass replay should execute this frame.
    bool ConsumeDualPassCaptureDemand(
        const Dx7CaptureConfig& cfg,
        bool& outWantScreenshot,
        bool& outWantVideoFrame
    ) noexcept;

    // Reads back Pass A (Vanilla scratch) and Pass B (BW backbuffer) textures at WorldEnd
    // (strictly after FXAA, before Loot Overlay and 2D HUD/cursor) and dispatches lossless
    // WIC PNG encoding onto the background worker thread.
    bool CaptureDualPassWorldEnd(
        D3D11Backend* backend,
        const Dx7CaptureConfig& cfg,
        ID3D11Texture2D* vanillaTex,
        ID3D11Texture2D* bwTex,
        bool wantScreenshot,
        bool wantVideoFrame
    );

    void GetLastSavedScreenshotPaths(std::wstring& outVanillaPath, std::wstring& outBwPath) const;

    // Blocks until all queued background PNG writes finish.
    void WaitForPendingWrites();

    // Drains queued PNG writes and joins the background worker thread cleanly.
    void Shutdown();

    CaptureStats GetStats() const noexcept;

private:
    struct ScreenshotJob {
        std::wstring outputDir;
        std::wstring vanillaPath;
        std::wstring bwPath;
        std::vector<uint8_t> vanillaRgba;
        std::vector<uint8_t> bwRgba;
        uint32_t width = 0u;
        uint32_t height = 0u;
    };

    void EnsureWorkerStartedLocked();
    void WorkerThreadMain();
    void OnVideoToggleHotkeyPressed() noexcept;

    static constexpr size_t kMaxQueuedScreenshotPairs = 3u;

    bool prevToggleDown_ = false;
    bool prevScreenshotDown_ = false;
    bool prevVideoDown_ = false;

    std::atomic<bool> liveVanillaPreview_{false};
    std::atomic<bool> pendingScreenshot_{false};
    std::atomic<bool> videoRecording_{false};
    std::atomic<uint32_t> shotSequence_{0u};

    mutable std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::condition_variable idleCv_;
    std::deque<ScreenshotJob> queue_;
    std::thread workerThread_;
    bool workerRunning_ = false;
    bool stopWorker_ = false;
    bool workerBusy_ = false;

    std::wstring lastVanillaPath_;
    std::wstring lastBwPath_;
    CaptureStats stats_{};
};

} // namespace bw::dx7
