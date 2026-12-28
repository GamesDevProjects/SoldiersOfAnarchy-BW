#include "dx7/dx7_capture.h"

#include "common/bw_logger.h"
#include "dx7/dx7_d3d11.h"

#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <utility>

namespace bw::dx7 {

namespace {

template <typename T>
void SafeRelease(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

struct ScopedComInit {
    bool initialized = false;
    bool ok = false;

    explicit ScopedComInit(DWORD coInitFlags = COINIT_MULTITHREADED) noexcept {
        const HRESULT hr = CoInitializeEx(nullptr, coInitFlags);
        if (SUCCEEDED(hr)) {
            initialized = true;
            ok = true;
        } else if (hr == RPC_E_CHANGED_MODE) {
            // Thread already initialized COM in a different apartment; WIC factory still works.
            ok = true;
        }
    }

    ~ScopedComInit() noexcept {
        if (initialized) {
            CoUninitialize();
        }
    }

    ScopedComInit(const ScopedComInit&) = delete;
    ScopedComInit& operator=(const ScopedComInit&) = delete;
};

std::string WideToUtf8LogString(const std::wstring& wide) {
    if (wide.empty()) {
        return std::string();
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8,
        0u,
        wide.data(),
        static_cast<int>(wide.size()),
        nullptr,
        0,
        nullptr,
        nullptr
    );
    if (needed <= 0) {
        return std::string("<path>");
    }
    std::string out(static_cast<size_t>(needed), '\0');
    const int written = WideCharToMultiByte(
        CP_UTF8,
        0u,
        wide.data(),
        static_cast<int>(wide.size()),
        out.data(),
        needed,
        nullptr,
        nullptr
    );
    if (written <= 0) {
        return std::string("<path>");
    }
    return out;
}

bool WriteRgba8PngWithFactory(
    IWICImagingFactory* factory,
    const std::wstring& filePath,
    const uint8_t* rgba8,
    uint32_t width,
    uint32_t height
) {
    if (!factory || filePath.empty() || !rgba8 || width == 0u || height == 0u) {
        return false;
    }

    const std::filesystem::path targetPath(filePath);
    if (targetPath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(targetPath.parent_path(), ec);
        if (ec) {
            BW_LOG_ERROR(
                "Capture: failed to create output directory '%s' (err=%d)",
                WideToUtf8LogString(targetPath.parent_path().wstring()).c_str(),
                ec.value()
            );
            return false;
        }
    }

    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;

    auto cleanup = [&]() noexcept {
        SafeRelease(frame);
        SafeRelease(encoder);
        SafeRelease(stream);
    };

    HRESULT hr = factory->CreateStream(&stream);
    if (FAILED(hr) || !stream) {
        BW_LOG_ERROR("Capture: WIC CreateStream failed (hr=0x%08X)", static_cast<unsigned>(hr));
        cleanup();
        return false;
    }

    hr = stream->InitializeFromFilename(filePath.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) {
        BW_LOG_ERROR(
            "Capture: WIC InitializeFromFilename('%s') failed (hr=0x%08X)",
            WideToUtf8LogString(filePath).c_str(),
            static_cast<unsigned>(hr)
        );
        cleanup();
        return false;
    }

    hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (FAILED(hr) || !encoder) {
        BW_LOG_ERROR("Capture: WIC CreateEncoder(PNG) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        cleanup();
        return false;
    }

    hr = encoder->Initialize(stream, WICBitmapEncoderNoCache);
    if (FAILED(hr)) {
        BW_LOG_ERROR("Capture: WIC encoder Initialize failed (hr=0x%08X)", static_cast<unsigned>(hr));
        cleanup();
        return false;
    }

    hr = encoder->CreateNewFrame(&frame, nullptr);
    if (FAILED(hr) || !frame) {
        BW_LOG_ERROR("Capture: WIC CreateNewFrame failed (hr=0x%08X)", static_cast<unsigned>(hr));
        cleanup();
        return false;
    }

    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) {
        BW_LOG_ERROR("Capture: WIC frame Initialize failed (hr=0x%08X)", static_cast<unsigned>(hr));
        cleanup();
        return false;
    }

    hr = frame->SetSize(width, height);
    if (FAILED(hr)) {
        BW_LOG_ERROR("Capture: WIC frame SetSize(%ux%u) failed (hr=0x%08X)",
                     static_cast<unsigned>(width),
                     static_cast<unsigned>(height),
                     static_cast<unsigned>(hr));
        cleanup();
        return false;
    }

    WICPixelFormatGUID pixelFormat = GUID_WICPixelFormat32bppBGRA;
    hr = frame->SetPixelFormat(&pixelFormat);
    if (FAILED(hr)) {
        BW_LOG_ERROR("Capture: WIC frame SetPixelFormat failed (hr=0x%08X)", static_cast<unsigned>(hr));
        cleanup();
        return false;
    }

    const bool wantBgra = (IsEqualGUID(pixelFormat, GUID_WICPixelFormat32bppBGRA) != FALSE);
    const bool wantRgba = (IsEqualGUID(pixelFormat, GUID_WICPixelFormat32bppRGBA) != FALSE);
    if (!wantBgra && !wantRgba) {
        BW_LOG_ERROR("Capture: WIC PNG encoder negotiated unsupported pixel format");
        cleanup();
        return false;
    }

    const UINT rowStride = width * 4u;
    if (wantRgba) {
        const UINT totalBytes = rowStride * height;
        hr = frame->WritePixels(height, rowStride, totalBytes, const_cast<BYTE*>(rgba8));
    } else {
        // Convert RGBA8 -> BGRA8 in bounded strips (<= 64 rows at a time) to avoid a second
        // full 4K frame allocation inside 32-bit x86 address space.
        constexpr uint32_t kStripRows = 64u;
        const uint32_t stripH = std::min<uint32_t>(height, kStripRows);
        std::vector<uint8_t> stripBuf(static_cast<size_t>(rowStride) * stripH);

        for (uint32_t y = 0u; y < height; y += stripH) {
            const uint32_t rows = std::min<uint32_t>(stripH, height - y);
            const size_t pixelCount = static_cast<size_t>(width) * rows;
            const uint8_t* src = rgba8 + static_cast<size_t>(y) * rowStride;
            uint8_t* dst = stripBuf.data();
            for (size_t i = 0u; i < pixelCount; ++i) {
                const size_t o = i * 4u;
                dst[o + 0] = src[o + 2];
                dst[o + 1] = src[o + 1];
                dst[o + 2] = src[o + 0];
                dst[o + 3] = src[o + 3];
            }
            hr = frame->WritePixels(rows, rowStride, rowStride * rows, dst);
            if (FAILED(hr)) {
                break;
            }
        }
    }

    if (FAILED(hr)) {
        BW_LOG_ERROR("Capture: WIC frame WritePixels failed (hr=0x%08X)", static_cast<unsigned>(hr));
        cleanup();
        return false;
    }

    hr = frame->Commit();
    if (FAILED(hr)) {
        BW_LOG_ERROR("Capture: WIC frame Commit failed (hr=0x%08X)", static_cast<unsigned>(hr));
        cleanup();
        return false;
    }

    hr = encoder->Commit();
    if (FAILED(hr)) {
        BW_LOG_ERROR("Capture: WIC encoder Commit failed (hr=0x%08X)", static_cast<unsigned>(hr));
        cleanup();
        return false;
    }

    cleanup();
    return true;
}

void ForceOpaqueAlpha(std::vector<uint8_t>& rgba8) noexcept {
    const size_t size = rgba8.size();
    for (size_t i = 3u; i < size; i += 4u) {
        rgba8[i] = 255u;
    }
}

void FormatScreenshotPairPaths(
    const std::wstring& outputDir,
    uint32_t seq,
    std::wstring& outVanillaPath,
    std::wstring& outBwPath
) {
    SYSTEMTIME st{};
    GetLocalTime(&st);

    wchar_t stem[64]{};
    std::swprintf(
        stem,
        sizeof(stem) / sizeof(stem[0]),
        L"shot_%04u%02u%02u_%02u%02u%02u_%03u",
        static_cast<unsigned>(st.wYear),
        static_cast<unsigned>(st.wMonth),
        static_cast<unsigned>(st.wDay),
        static_cast<unsigned>(st.wHour),
        static_cast<unsigned>(st.wMinute),
        static_cast<unsigned>(st.wSecond),
        static_cast<unsigned>(seq % 1000u)
    );

    const std::filesystem::path dirPath(outputDir);
    outVanillaPath = (dirPath / (std::wstring(stem) + L"_before_vanilla.png")).wstring();
    outBwPath = (dirPath / (std::wstring(stem) + L"_after_bw.png")).wstring();
}

} // namespace

bool WriteRgba8PngWic(
    const std::wstring& filePath,
    const uint8_t* rgba8,
    uint32_t width,
    uint32_t height
) {
    if (filePath.empty() || !rgba8 || width == 0u || height == 0u) {
        return false;
    }

    ScopedComInit com(COINIT_MULTITHREADED);
    if (!com.ok) {
        BW_LOG_ERROR("Capture: CoInitializeEx failed in WriteRgba8PngWic");
        return false;
    }

    IWICImagingFactory* factory = nullptr;
    const HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        __uuidof(IWICImagingFactory),
        reinterpret_cast<void**>(&factory)
    );
    if (FAILED(hr) || !factory) {
        BW_LOG_ERROR("Capture: CoCreateInstance(CLSID_WICImagingFactory) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    const bool ok = WriteRgba8PngWithFactory(factory, filePath, rgba8, width, height);
    SafeRelease(factory);
    return ok;
}

bool ReadPngToRgba8Wic(
    const std::wstring& filePath,
    std::vector<uint8_t>& outRgba8,
    uint32_t& outWidth,
    uint32_t& outHeight
) {
    outRgba8.clear();
    outWidth = 0u;
    outHeight = 0u;
    if (filePath.empty()) {
        return false;
    }

    ScopedComInit com(COINIT_MULTITHREADED);
    if (!com.ok) {
        return false;
    }

    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;

    auto cleanup = [&]() noexcept {
        SafeRelease(converter);
        SafeRelease(frame);
        SafeRelease(decoder);
        SafeRelease(factory);
    };

    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        __uuidof(IWICImagingFactory),
        reinterpret_cast<void**>(&factory)
    );
    if (FAILED(hr) || !factory) {
        cleanup();
        return false;
    }

    hr = factory->CreateDecoderFromFilename(
        filePath.c_str(),
        nullptr,
        GENERIC_READ,
        WICDecodeMetadataCacheOnDemand,
        &decoder
    );
    if (FAILED(hr) || !decoder) {
        cleanup();
        return false;
    }

    hr = decoder->GetFrame(0u, &frame);
    if (FAILED(hr) || !frame) {
        cleanup();
        return false;
    }

    UINT w = 0u;
    UINT h = 0u;
    hr = frame->GetSize(&w, &h);
    if (FAILED(hr) || w == 0u || h == 0u) {
        cleanup();
        return false;
    }

    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr) || !converter) {
        cleanup();
        return false;
    }

    bool convertedToBgra = false;
    hr = converter->Initialize(
        frame,
        GUID_WICPixelFormat32bppRGBA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0,
        WICBitmapPaletteTypeCustom
    );
    if (FAILED(hr)) {
        hr = converter->Initialize(
            frame,
            GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom
        );
        if (FAILED(hr)) {
            cleanup();
            return false;
        }
        convertedToBgra = true;
    }

    const UINT stride = w * 4u;
    const size_t totalBytes = static_cast<size_t>(stride) * h;
    outRgba8.resize(totalBytes);
    hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(totalBytes), outRgba8.data());
    if (FAILED(hr)) {
        outRgba8.clear();
        cleanup();
        return false;
    }

    if (convertedToBgra) {
        const size_t pixelCount = static_cast<size_t>(w) * h;
        for (size_t i = 0u; i < pixelCount; ++i) {
            std::swap(outRgba8[i * 4u + 0], outRgba8[i * 4u + 2]);
        }
    }

    outWidth = w;
    outHeight = h;
    cleanup();
    return true;
}

// ---------------------------------------------------------------------------
// Dx7CaptureController
// ---------------------------------------------------------------------------

Dx7CaptureController::~Dx7CaptureController() {
    Shutdown();
}

void Dx7CaptureController::PollHotkeys(const Dx7CaptureConfig& cfg) noexcept {
    if (!cfg.enabled) {
        prevToggleDown_ = false;
        prevScreenshotDown_ = false;
        prevVideoDown_ = false;
        return;
    }

    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0u;
    if (fg != nullptr) {
        GetWindowThreadProcessId(fg, &fgPid);
    }

    const bool toggleDown = (GetAsyncKeyState(cfg.toggleVanillaKey) & 0x8000) != 0;
    const bool shotDown = (GetAsyncKeyState(cfg.screenshotKey) & 0x8000) != 0;
    const bool videoDown = (GetAsyncKeyState(cfg.videoKey) & 0x8000) != 0;

    if (fg == nullptr || fgPid != GetCurrentProcessId()) {
        // Track key states without triggering so returning focus while holding a key never misfires.
        prevToggleDown_ = toggleDown;
        prevScreenshotDown_ = shotDown;
        prevVideoDown_ = videoDown;
        return;
    }

    if (toggleDown && !prevToggleDown_) {
        const bool next = !liveVanillaPreview_.load(std::memory_order_acquire);
        liveVanillaPreview_.store(next, std::memory_order_release);
        BW_LOG_INFO("Capture: Live Vanilla Preview %s (vk=%d)", next ? "ON" : "OFF", cfg.toggleVanillaKey);
    }

    if (shotDown && !prevScreenshotDown_) {
        pendingScreenshot_.store(true, std::memory_order_release);
        BW_LOG_INFO("Capture: Dual-pass screenshot requested (vk=%d)", cfg.screenshotKey);
    }

    if (videoDown && !prevVideoDown_) {
        OnVideoToggleHotkeyPressed();
    }

    prevToggleDown_ = toggleDown;
    prevScreenshotDown_ = shotDown;
    prevVideoDown_ = videoDown;
}

void Dx7CaptureController::OnVideoToggleHotkeyPressed() noexcept {
    // Hook point for CAP-02 dual-pass FFmpeg video recording.
    BW_LOG_INFO("Capture: Video recording hotkey pressed (CAP-02 video pipe not yet attached)");
}

bool Dx7CaptureController::IsLiveVanillaPreview(const Dx7CaptureConfig& cfg) const noexcept {
    return cfg.enabled && liveVanillaPreview_.load(std::memory_order_acquire);
}

bool Dx7CaptureController::IsVideoRecording(const Dx7CaptureConfig& cfg) const noexcept {
    return cfg.enabled && videoRecording_.load(std::memory_order_acquire);
}

bool Dx7CaptureController::HasPendingDualPassCapture(const Dx7CaptureConfig& cfg) const noexcept {
    if (!cfg.enabled) {
        return false;
    }
    return pendingScreenshot_.load(std::memory_order_acquire) ||
           videoRecording_.load(std::memory_order_acquire);
}

void Dx7CaptureController::SetLiveVanillaPreview(bool enabled) noexcept {
    liveVanillaPreview_.store(enabled, std::memory_order_release);
}

void Dx7CaptureController::RequestScreenshot() noexcept {
    pendingScreenshot_.store(true, std::memory_order_release);
}

void Dx7CaptureController::SetVideoRecordingForTest(bool active) noexcept {
    videoRecording_.store(active, std::memory_order_release);
}

bool Dx7CaptureController::ConsumeDualPassCaptureDemand(
    const Dx7CaptureConfig& cfg,
    bool& outWantScreenshot,
    bool& outWantVideoFrame
) noexcept {
    outWantScreenshot = false;
    outWantVideoFrame = false;
    if (!cfg.enabled) {
        return false;
    }
    outWantScreenshot = pendingScreenshot_.exchange(false, std::memory_order_acq_rel);
    outWantVideoFrame = videoRecording_.load(std::memory_order_acquire);
    return outWantScreenshot || outWantVideoFrame;
}

bool Dx7CaptureController::CaptureDualPassWorldEnd(
    D3D11Backend* backend,
    const Dx7CaptureConfig& cfg,
    ID3D11Texture2D* vanillaTex,
    ID3D11Texture2D* bwTex,
    bool wantScreenshot,
    bool wantVideoFrame
) {
    if (!cfg.enabled || !backend || !vanillaTex || !bwTex) {
        return false;
    }
    if (!wantScreenshot && !wantVideoFrame) {
        return true;
    }

    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        ++stats_.dualPassCaptures;
    }

    if (wantScreenshot) {
        std::vector<uint8_t> vanillaRgba;
        std::vector<uint8_t> bwRgba;
        uint32_t vw = 0u, vh = 0u;
        uint32_t bwW = 0u, bwH = 0u;

        if (!backend->ReadbackTexture2D(vanillaTex, 0u, vanillaRgba, vw, vh) ||
            !backend->ReadbackTexture2D(bwTex, 0u, bwRgba, bwW, bwH) ||
            vw == 0u || vh == 0u || vw != bwW || vh != bwH) {
            BW_LOG_ERROR("Capture: failed to read back dual-pass WorldEnd textures");
            std::lock_guard<std::mutex> lock(queueMutex_);
            ++stats_.screenshotsFailed;
            return false;
        }

        // Game world targets may carry non-255 alpha (matching PresentSurface's float4(c.rgb, 1.0)).
        ForceOpaqueAlpha(vanillaRgba);
        ForceOpaqueAlpha(bwRgba);

        const std::wstring outDir = ResolveDx7CaptureOutputDir(cfg);
        const uint32_t seq = shotSequence_.fetch_add(1u, std::memory_order_relaxed) + 1u;
        ScreenshotJob job{};
        job.outputDir = outDir;
        FormatScreenshotPairPaths(outDir, seq, job.vanillaPath, job.bwPath);
        job.vanillaRgba = std::move(vanillaRgba);
        job.bwRgba = std::move(bwRgba);
        job.width = vw;
        job.height = vh;

        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (queue_.size() >= kMaxQueuedScreenshotPairs) {
                ++stats_.screenshotsDropped;
                BW_LOG_WARN("Capture: screenshot queue full (%zu pending); dropping capture pair", queue_.size());
                return false;
            }
            EnsureWorkerStartedLocked();
            queue_.push_back(std::move(job));
            ++stats_.screenshotsQueued;
        }
        queueCv_.notify_one();
    }

    // CAP-02 video frame submission hook point (when wantVideoFrame is true).
    return true;
}

void Dx7CaptureController::GetLastSavedScreenshotPaths(
    std::wstring& outVanillaPath,
    std::wstring& outBwPath
) const {
    std::lock_guard<std::mutex> lock(queueMutex_);
    outVanillaPath = lastVanillaPath_;
    outBwPath = lastBwPath_;
}

void Dx7CaptureController::WaitForPendingWrites() {
    std::unique_lock<std::mutex> lock(queueMutex_);
    idleCv_.wait(lock, [this]() {
        return queue_.empty() && !workerBusy_;
    });
}

void Dx7CaptureController::Shutdown() {
    std::thread toJoin;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (!workerRunning_) {
            queue_.clear();
            return;
        }
        stopWorker_ = true;
        queueCv_.notify_all();
        toJoin = std::move(workerThread_);
        workerRunning_ = false;
    }
    if (toJoin.joinable()) {
        toJoin.join();
    }
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        stopWorker_ = false;
        workerBusy_ = false;
        queue_.clear();
    }
}

CaptureStats Dx7CaptureController::GetStats() const noexcept {
    std::lock_guard<std::mutex> lock(queueMutex_);
    return stats_;
}

void Dx7CaptureController::EnsureWorkerStartedLocked() {
    if (workerRunning_) {
        return;
    }
    stopWorker_ = false;
    workerRunning_ = true;
    workerThread_ = std::thread(&Dx7CaptureController::WorkerThreadMain, this);
}

void Dx7CaptureController::WorkerThreadMain() {
    ScopedComInit com(COINIT_MULTITHREADED);
    IWICImagingFactory* factory = nullptr;
    if (com.ok) {
        const HRESULT hr = CoCreateInstance(
            CLSID_WICImagingFactory,
            nullptr,
            CLSCTX_INPROC_SERVER,
            __uuidof(IWICImagingFactory),
            reinterpret_cast<void**>(&factory)
        );
        if (FAILED(hr) || !factory) {
            BW_LOG_ERROR("Capture worker: CoCreateInstance(CLSID_WICImagingFactory) failed (hr=0x%08X)", static_cast<unsigned>(hr));
            SafeRelease(factory);
        }
    } else {
        BW_LOG_ERROR("Capture worker: CoInitializeEx(COINIT_MULTITHREADED) failed");
    }

    for (;;) {
        ScreenshotJob job{};
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [this]() {
                return stopWorker_ || !queue_.empty();
            });
            if (queue_.empty()) {
                if (stopWorker_) {
                    break;
                }
                continue;
            }
            job = std::move(queue_.front());
            queue_.pop_front();
            workerBusy_ = true;
        }

        bool okA = false;
        bool okB = false;
        if (factory != nullptr) {
            okA = WriteRgba8PngWithFactory(
                factory,
                job.vanillaPath,
                job.vanillaRgba.data(),
                job.width,
                job.height
            );
            okB = WriteRgba8PngWithFactory(
                factory,
                job.bwPath,
                job.bwRgba.data(),
                job.width,
                job.height
            );
        }

        if (okA && okB) {
            BW_LOG_INFO(
                "Capture: saved dual-pass PNG pair (%ux%u): '%s' and '%s'",
                static_cast<unsigned>(job.width),
                static_cast<unsigned>(job.height),
                WideToUtf8LogString(job.vanillaPath).c_str(),
                WideToUtf8LogString(job.bwPath).c_str()
            );
        } else {
            BW_LOG_ERROR(
                "Capture: failed saving PNG pair (vanilla=%d, bw=%d): '%s' / '%s'",
                okA ? 1 : 0,
                okB ? 1 : 0,
                WideToUtf8LogString(job.vanillaPath).c_str(),
                WideToUtf8LogString(job.bwPath).c_str()
            );
        }

        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (okA && okB) {
                ++stats_.screenshotsWritten;
                lastVanillaPath_ = job.vanillaPath;
                lastBwPath_ = job.bwPath;
            } else {
                ++stats_.screenshotsFailed;
            }
            workerBusy_ = false;
            if (queue_.empty()) {
                idleCv_.notify_all();
            }
        }
    }

    SafeRelease(factory);
}

} // namespace bw::dx7
