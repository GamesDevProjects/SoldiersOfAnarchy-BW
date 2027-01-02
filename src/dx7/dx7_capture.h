#pragma once

#ifdef BW_ENABLE_CAPTURE_AB

#include "dx7/dx7_config.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct ID3D11Texture2D;

namespace bw::dx7 {

class D3D11Backend;

enum class VideoEncoderMode : uint8_t {
    Nvenc = 0u,
    Libx264 = 1u,
};

struct CaptureStats {
    uint64_t screenshotsQueued = 0;
    uint64_t screenshotsWritten = 0;
    uint64_t screenshotsFailed = 0;
    uint64_t screenshotsDropped = 0;
    uint64_t dualPassCaptures = 0;
    uint64_t videoSessionsStarted = 0;
    uint64_t videoPairsQueued = 0;
    uint64_t videoPairsWritten = 0;
    uint64_t videoPairsDropped = 0;
    uint64_t videoEncoderFallbacks = 0;
};

struct VideoFramePair {
    std::vector<uint8_t> vanillaRgba;
    std::vector<uint8_t> bwRgba;
    uint32_t width = 0u;
    uint32_t height = 0u;
};

struct PairedFrameQueueStats {
    size_t capacity = 0u;
    size_t currentSize = 0u;
    uint64_t pushedPairs = 0u;
    uint64_t poppedPairs = 0u;
    uint64_t droppedPairs = 0u;
};

struct CaptureHelpOverlayRow {
    std::wstring keyLabel;
    std::wstring description;
};

struct CaptureHelpTelemetry {
    uint64_t vasUsedBytes = 0u;
    uint64_t vasTotalBytes = 0u;
    uint64_t ramWorkingSetBytes = 0u;
    uint64_t ramPrivateBytes = 0u;
    uint64_t vramUsedBytes = 0u;
    uint64_t vramBudgetBytes = 0u;
    bool vramAvailable = false;
    size_t cachedTextures = 0u;
    size_t cachedMeshes = 0u;
    uint64_t cacheClears = 0u;
};

struct CaptureHelpOverlayContent {
    std::wstring title;
    std::vector<CaptureHelpOverlayRow> rows;
    std::vector<std::wstring> telemetryLines;
    std::wstring footer;
};

// Formats a Win32 virtual-key code into a crisp display label for the F1-hold help overlay
// (F1..F24, A..Z, 0..9, Insert/Home/Delete/etc., fallback VK_<n>).
std::wstring FormatCaptureVirtualKeyLabel(int vk);

// Formats live RAM, 32-bit VAS, GPU VRAM, and D3D11 cache telemetry into 4 compact ASCII-safe
// lines rounded to integer MiB (strictly zero em dashes).
std::vector<std::wstring> FormatCaptureHelpTelemetryLines(const CaptureHelpTelemetry& t);

// Builds the title, structured hotkey table, optional live telemetry section, and footer for the
// Capture-mode F1-hold help plaque dynamically from the active Dx7CaptureConfig key bindings
// (zero em dashes).
CaptureHelpOverlayContent BuildCaptureHelpOverlayLines(
    const Dx7CaptureConfig& cfg,
    const CaptureHelpTelemetry* telemetry = nullptr
);

// Pure unsigned wrap-safe throttle predicate for F1 help overlay telemetry sampling.
// Returns true immediately on the rising edge (!wasVisible) or once intervalMs has elapsed.
bool ShouldRefreshCaptureTelemetry(
    bool wasVisible,
    uint64_t lastSampleTickMs,
    uint64_t nowTickMs,
    uint64_t intervalMs
) noexcept;

// Computes aspect-preserving even video capture dimensions (>= 2) required by H.264 yuv420p.
// When srcH <= targetMaxHeight, keeps srcW x srcH rounded down to even (>= 2) without upscaling.
// Otherwise scales proportionally to targetMaxHeight and rounds both dimensions to even (>= 2).
void ComputeCaptureVideoDimensions(
    uint32_t srcW,
    uint32_t srcH,
    uint32_t targetMaxHeight,
    uint32_t& outW,
    uint32_t& outH
) noexcept;

// Resolves ffmpeg.exe path: returns cfg.ffmpegPath if it exists as a regular file,
// otherwise falls back to "ffmpeg.exe" on PATH.
std::wstring ResolveFfmpegExecutablePath(const Dx7CaptureConfig& cfg);

// Builds the exact ffmpeg.exe command line for rawvideo RGBA stdin piping into H.264 MP4
// (video-only, no audio), supporting h264_nvenc primary and libx264 fallback encoders.
std::wstring BuildFfmpegCommandLine(
    const std::wstring& ffmpegExe,
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    VideoEncoderMode encoderMode,
    const std::wstring& outputPath
);

// Returns true if BOTH Win32 waitable handles remain non-signaled for the full waitMs window.
// Returns false immediately if either handle is null or signals exit before waitMs elapses.
bool WaitBothHandlesAlive(HANDLE handleA, HANDLE handleB, DWORD waitMs) noexcept;

// Abstract video encoder child stream (implemented by FfmpegChildProcess in production
// and injectable in unit tests to verify NVENC -> libx264 fallback and dual finalization).
class IVideoEncoderProcess {
public:
    virtual ~IVideoEncoderProcess() = default;
    virtual bool Launch(const std::wstring& cmdLine, VideoEncoderMode mode, bool isBwStream) noexcept = 0;
    virtual bool WriteAll(const uint8_t* data, size_t byteCount) noexcept = 0;
    virtual bool HasExited(DWORD waitMs = 0u) const noexcept = 0;
    virtual HANDLE WaitHandle() const noexcept = 0;
    virtual void CloseStdin() noexcept = 0;
    virtual void AbortAndClose() noexcept = 0;
    virtual bool FinishAfterWait(DWORD& outExitCode, bool& outTimedOut) noexcept = 0;
};

// Bounded thread-safe locked-pair frame queue with recycled RGBA buffer pool.
// Under backpressure (queue full), BOTH frames of the incoming pair are dropped together
// and returned to the pool, guaranteeing identical frame counts and zero drift between A and B.
class PairedFrameQueue final {
public:
    static constexpr size_t kDefaultCapacity = 12u;

    explicit PairedFrameQueue(size_t capacity = kDefaultCapacity);
    ~PairedFrameQueue() = default;

    PairedFrameQueue(const PairedFrameQueue&) = delete;
    PairedFrameQueue& operator=(const PairedFrameQueue&) = delete;

    // Resets queue state, counters, and recycled buffer pool for a new recording session.
    void Reset(size_t newCapacity = 0u);

    // Acquires a recycled RGBA buffer (sized to byteCount) to avoid per-frame heap churn.
    std::vector<uint8_t> AcquireBuffer(size_t byteCount);

    // Returns a consumed RGBA buffer to the bounded free pool.
    void RecycleBuffer(std::vector<uint8_t>&& buf) noexcept;

    // Non-blocking locked-pair push. Drops BOTH frames together if full or closed.
    bool Push(VideoFramePair&& pair);

    // Waits up to timeoutMs for queue space (used while draining final in-flight GPU slots on stop),
    // dropping BOTH frames together if still full or closed.
    bool PushWait(VideoFramePair&& pair, uint32_t timeoutMs);

    // Blocks until a pair is available or the queue is closed and empty.
    // Continues draining remaining pairs after Close() until empty.
    bool PopWait(VideoFramePair& outPair);

    // Signals no more pairs will be pushed and wakes all waiting consumers/producers.
    void Close() noexcept;

    // Drops and recycles any remaining queued pairs (e.g. on fatal encoder abort).
    void ClearRemaining() noexcept;

    PairedFrameQueueStats GetStats() const noexcept;

private:
    void RecyclePairLocked(VideoFramePair& pair) noexcept;

    mutable std::mutex mutex_;
    std::condition_variable notEmptyCv_;
    std::condition_variable notFullCv_;
    size_t capacity_ = kDefaultCapacity;
    bool closed_ = false;
    std::deque<VideoFramePair> queue_;
    std::vector<std::vector<uint8_t>> freeBuffers_;
    uint64_t pushedPairs_ = 0u;
    uint64_t poppedPairs_ = 0u;
    uint64_t droppedPairs_ = 0u;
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
// F11 synchronized dual-pass FFmpeg video recording) and background encoder workers.
class Dx7CaptureController final {
public:
    static constexpr DWORD kFfmpegFinalizeTimeoutMs = 90000u;

    using VideoFrameSinkFn = std::function<bool(const VideoFramePair& pair)>;
    using VideoEncoderProcessFactoryFn = std::function<std::unique_ptr<IVideoEncoderProcess>()>;

    Dx7CaptureController() = default;
    ~Dx7CaptureController();

    Dx7CaptureController(const Dx7CaptureController&) = delete;
    Dx7CaptureController& operator=(const Dx7CaptureController&) = delete;

    // Polls edge-triggered hotkeys once per frame ONLY when cfg.enabled is true
    // and the current foreground window belongs to this process.
    void PollHotkeys(const Dx7CaptureConfig& cfg) noexcept;

    bool IsHelpOverlayVisible(const Dx7CaptureConfig& cfg) const noexcept;
    bool IsLiveVanillaPreview(const Dx7CaptureConfig& cfg) const noexcept;
    bool IsVideoRecording(const Dx7CaptureConfig& cfg) const noexcept;
    bool HasPendingScreenshot(const Dx7CaptureConfig& cfg) const noexcept;
    bool HasPendingDualPassCapture(const Dx7CaptureConfig& cfg) const noexcept;

    // Programmatic state/trigger helpers (for hotkeys, scene gating, and unit tests).
    void SetHelpOverlayHeld(bool held) noexcept;
    void SetLiveVanillaPreview(bool enabled) noexcept;
    void RequestScreenshot() noexcept;
    void ClearPendingScreenshot() noexcept;
    void RequestVideoToggle() noexcept;
    bool ConsumePendingVideoToggle() noexcept;
    void ClearPendingVideoToggle() noexcept;
    void SetVideoRecordingForTest(bool active) noexcept;
    void SetVideoFrameSinkForTest(VideoFrameSinkFn sink);
    void SetVideoEncoderProcessFactoryForTest(VideoEncoderProcessFactoryFn factory);
    void SetForceAcquireBufferBadAllocOnStopForTest(bool force) noexcept;
    void SetNvencProbeTimingsForTest(
        DWORD launchCheckMs,
        DWORD firstFrameCheckMs,
        DWORD probeWindowMs
    ) noexcept;

    // Starts/stops synchronized dual video recording (Mission-only, gated by caller).
    bool StartVideoRecording(
        D3D11Backend* backend,
        const Dx7CaptureConfig& cfg,
        uint32_t srcW,
        uint32_t srcH
    ) noexcept;

    // Phase 1 of non-blocking stop: drains the 3-slot GPU staging ring, releases the async ring,
    // closes the session queue, and extracts the joinable writer thread WITHOUT calling join().
    // Safe to call while holding Dx7Direct3DDevice::deviceMutex_.
    std::thread BeginStopVideoRecording(D3D11Backend* backend) noexcept;

    // Phase 2 of stop: joins the extracted writer thread outside deviceMutex_ and optionally
    // waits for all active background FFmpeg +faststart finalizer threads.
    void FinishStopVideoRecording(std::thread& writerThread, bool waitForFinalizers = false) noexcept;

    // Synchronous stop (Phase 1 + Phase 2 with waitForFinalizers=true).
    // Never call while holding Dx7Direct3DDevice::deviceMutex_.
    void StopVideoRecording(D3D11Backend* backend) noexcept;

    // Reaps already-finished background FFmpeg finalizers without blocking.
    void ReapCompletedVideoFinalizers() noexcept;

    // Blocks until all active background FFmpeg finalizer threads exit cleanly.
    void WaitForPendingVideoFinalizations() noexcept;

    // Consumes pending screenshot / active video frame demand at WorldEnd.
    // Returns true when dual-pass replay should execute this frame.
    bool ConsumeDualPassCaptureDemand(
        const Dx7CaptureConfig& cfg,
        bool& outWantScreenshot,
        bool& outWantVideoFrame,
        bool allowVideo = true
    ) noexcept;

    // Captures Pass A (Vanilla scratch) and Pass B (BW backbuffer) textures at WorldEnd
    // (strictly after FXAA, before Loot Overlay and 2D HUD/cursor): dispatches WIC PNG
    // encoding when wantScreenshot is true, and submits GPU-downsampled pairs through the
    // 3-slot async staging ring to the dual FFmpeg writer when wantVideoFrame is true.
    // When outStoppedWriter is non-null and mid-recording resolution change stops the session,
    // returns the joinable writer thread instead of joining under caller locks.
    bool CaptureDualPassWorldEnd(
        D3D11Backend* backend,
        const Dx7CaptureConfig& cfg,
        ID3D11Texture2D* vanillaTex,
        ID3D11Texture2D* bwTex,
        bool wantScreenshot,
        bool wantVideoFrame,
        std::thread* outStoppedWriter = nullptr
    ) noexcept;

    void GetLastSavedScreenshotPaths(std::wstring& outVanillaPath, std::wstring& outBwPath) const;
    void GetLastSavedVideoPaths(std::wstring& outVanillaPath, std::wstring& outBwPath) const;

    // Blocks until all queued background PNG writes finish.
    void WaitForPendingWrites();

    // Stops any active video recording, drains queued PNG writes, and joins all workers cleanly.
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

    struct VideoSessionParams {
        std::wstring ffmpegExe;
        std::wstring outputDir;
        std::wstring vanillaPath;
        std::wstring bwPath;
        uint32_t width = 0u;
        uint32_t height = 0u;
        uint32_t fps = 60u;
        std::shared_ptr<PairedFrameQueue> queue;
        std::shared_ptr<std::atomic<bool>> writerDone;
        VideoFrameSinkFn testSink;
        VideoEncoderProcessFactoryFn processFactory;
    };

    struct PendingFinalizer {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    void EnsureWorkerStartedLocked();
    void WorkerThreadMain();
    void VideoWriterThreadMain(VideoSessionParams params);
    void TrackBackgroundThread(std::thread&& thread, std::shared_ptr<std::atomic<bool>> done) noexcept;
    bool LaunchManagedFinalizer(
        std::unique_ptr<IVideoEncoderProcess>& procA,
        std::unique_ptr<IVideoEncoderProcess>& procB,
        const VideoSessionParams& params,
        VideoEncoderMode activeMode,
        uint64_t writtenPairs,
        uint64_t droppedPairs
    ) noexcept;
    void OnVideoToggleHotkeyPressed() noexcept;

    static constexpr size_t kMaxQueuedScreenshotPairs = 3u;

    bool prevToggleDown_ = false;
    bool prevScreenshotDown_ = false;
    bool prevVideoDown_ = false;

    std::atomic<bool> helpOverlayHeld_{false};
    std::atomic<bool> liveVanillaPreview_{false};
    std::atomic<bool> pendingScreenshot_{false};
    std::atomic<bool> pendingVideoToggle_{false};
    std::atomic<bool> videoRecording_{false};
    std::atomic<uint32_t> shotSequence_{0u};
    std::atomic<bool> forceAcquireBufferBadAllocOnStop_{false};
    std::atomic<DWORD> nvencLaunchCheckMs_{35u};
    std::atomic<DWORD> nvencFirstFrameCheckMs_{150u};
    std::atomic<DWORD> nvencProbeWindowMs_{600u};

    mutable std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::condition_variable idleCv_;
    std::deque<ScreenshotJob> queue_;
    std::thread workerThread_;
    bool workerRunning_ = false;
    bool stopWorker_ = false;
    bool workerBusy_ = false;

    mutable std::mutex videoMutex_;
    std::thread videoWriterThread_;
    std::shared_ptr<std::atomic<bool>> videoWriterDone_;
    std::shared_ptr<PairedFrameQueue> activeVideoQueue_;
    bool videoSessionActive_ = false;
    uint32_t videoCaptureW_ = 0u;
    uint32_t videoCaptureH_ = 0u;
    std::wstring lastVideoVanillaPath_;
    std::wstring lastVideoBwPath_;
    VideoFrameSinkFn videoTestSink_;
    VideoEncoderProcessFactoryFn videoProcessFactory_;

    mutable std::mutex finalizerMutex_;
    std::vector<PendingFinalizer> finalizers_;

    std::wstring lastVanillaPath_;
    std::wstring lastBwPath_;
    CaptureStats stats_{};
};

} // namespace bw::dx7

#endif // BW_ENABLE_CAPTURE_AB
