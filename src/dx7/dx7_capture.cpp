#include "dx7/dx7_capture.h"

#include "common/bw_logger.h"
#include "dx7/dx7_d3d11.h"

#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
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

std::wstring QuoteWindowsCommandArg(const std::wstring& arg) {
    std::wstring out;
    out.reserve(arg.size() + 4u);
    out.push_back(L'"');
    size_t backslashes = 0u;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++backslashes;
        } else if (ch == L'"') {
            out.append(backslashes * 2u + 1u, L'\\');
            out.push_back(L'"');
            backslashes = 0u;
        } else {
            if (backslashes > 0u) {
                out.append(backslashes, L'\\');
                backslashes = 0u;
            }
            out.push_back(ch);
        }
    }
    if (backslashes > 0u) {
        out.append(backslashes * 2u, L'\\');
    }
    out.push_back(L'"');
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

void FormatVideoPairPaths(
    const std::wstring& outputDir,
    std::wstring& outVanillaPath,
    std::wstring& outBwPath
) {
    SYSTEMTIME st{};
    GetLocalTime(&st);

    wchar_t baseStem[64]{};
    std::swprintf(
        baseStem,
        sizeof(baseStem) / sizeof(baseStem[0]),
        L"clip_%04u%02u%02u_%02u%02u%02u",
        static_cast<unsigned>(st.wYear),
        static_cast<unsigned>(st.wMonth),
        static_cast<unsigned>(st.wDay),
        static_cast<unsigned>(st.wHour),
        static_cast<unsigned>(st.wMinute),
        static_cast<unsigned>(st.wSecond)
    );

    const std::filesystem::path dirPath(outputDir);
    std::wstring stem(baseStem);
    for (uint32_t suffix = 0u; suffix < 100u; ++suffix) {
        if (suffix > 0u) {
            wchar_t suf[16]{};
            std::swprintf(suf, sizeof(suf) / sizeof(suf[0]), L"_%02u", static_cast<unsigned>(suffix));
            stem = std::wstring(baseStem) + suf;
        }
        const std::wstring candA = (dirPath / (stem + L"_before_vanilla.mp4")).wstring();
        const std::wstring candB = (dirPath / (stem + L"_after_bw.mp4")).wstring();
        const bool existsA = (GetFileAttributesW(candA.c_str()) != INVALID_FILE_ATTRIBUTES);
        const bool existsB = (GetFileAttributesW(candB.c_str()) != INVALID_FILE_ATTRIBUTES);
        if (!existsA && !existsB) {
            outVanillaPath = candA;
            outBwPath = candB;
            return;
        }
    }

    outVanillaPath = (dirPath / (std::wstring(baseStem) + L"_before_vanilla.mp4")).wstring();
    outBwPath = (dirPath / (std::wstring(baseStem) + L"_after_bw.mp4")).wstring();
}

const char* EncoderModeName(VideoEncoderMode mode) noexcept {
    return (mode == VideoEncoderMode::Nvenc) ? "h264_nvenc" : "libx264";
}

// Manages one hidden ffmpeg.exe child process with an isolated non-inheritable parent stdin write pipe.
class FfmpegChildProcess final : public IVideoEncoderProcess {
public:
    FfmpegChildProcess() = default;
    ~FfmpegChildProcess() override { AbortAndClose(); }

    FfmpegChildProcess(const FfmpegChildProcess&) = delete;
    FfmpegChildProcess& operator=(const FfmpegChildProcess&) = delete;

    bool Launch(const std::wstring& cmdLine, VideoEncoderMode /*mode*/, bool /*isBwStream*/) noexcept override {
        try {
            AbortAndClose();

            SECURITY_ATTRIBUTES saInherit{};
            saInherit.nLength = sizeof(saInherit);
            saInherit.bInheritHandle = TRUE;
            saInherit.lpSecurityDescriptor = nullptr;

            HANDLE stdinRead = nullptr;
            HANDLE stdinWrite = nullptr;
            // 1 MiB pipe buffer smooths per-frame writes while keeping memory footprint small.
            if (!CreatePipe(&stdinRead, &stdinWrite, &saInherit, 1024u * 1024u)) {
                BW_LOG_ERROR("Capture video: CreatePipe failed (err=%lu)", static_cast<unsigned long>(GetLastError()));
                return false;
            }

            // Critical: parent write end must NEVER be inherited by any child process
            // (so child 2 never holds child 1's stdin pipe open after parent closes it).
            if (!SetHandleInformation(stdinWrite, HANDLE_FLAG_INHERIT, 0u)) {
                BW_LOG_ERROR("Capture video: SetHandleInformation(HANDLE_FLAG_INHERIT, 0) failed (err=%lu)",
                             static_cast<unsigned long>(GetLastError()));
                CloseHandle(stdinRead);
                CloseHandle(stdinWrite);
                return false;
            }

            // Redirect stdout/stderr to NUL so ffmpeg never blocks on a full console/pipe buffer.
            HANDLE nulOut = CreateFileW(
                L"NUL",
                GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                &saInherit,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr
            );

            STARTUPINFOEXW siEx{};
            siEx.StartupInfo.cb = sizeof(STARTUPINFOEXW);
            siEx.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            siEx.StartupInfo.hStdInput = stdinRead;
            siEx.StartupInfo.hStdOutput = (nulOut != INVALID_HANDLE_VALUE) ? nulOut : nullptr;
            siEx.StartupInfo.hStdError = (nulOut != INVALID_HANDLE_VALUE) ? nulOut : nullptr;

            HANDLE inheritList[2]{};
            DWORD inheritCount = 0u;
            inheritList[inheritCount++] = stdinRead;
            if (nulOut != INVALID_HANDLE_VALUE) {
                inheritList[inheritCount++] = nulOut;
            }

            std::vector<uint8_t> attrBuf;
            bool attrListReady = false;
            SIZE_T attrSize = 0u;
            InitializeProcThreadAttributeList(nullptr, 1u, 0u, &attrSize);
            if (attrSize > 0u) {
                attrBuf.resize(attrSize);
                siEx.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
                if (InitializeProcThreadAttributeList(siEx.lpAttributeList, 1u, 0u, &attrSize)) {
                    if (UpdateProcThreadAttribute(
                            siEx.lpAttributeList,
                            0u,
                            PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                            inheritList,
                            inheritCount * sizeof(HANDLE),
                            nullptr,
                            nullptr)) {
                        attrListReady = true;
                    } else {
                        DeleteProcThreadAttributeList(siEx.lpAttributeList);
                        siEx.lpAttributeList = nullptr;
                    }
                } else {
                    siEx.lpAttributeList = nullptr;
                }
            }

            if (!attrListReady) {
                siEx.StartupInfo.cb = sizeof(STARTUPINFOW);
            }

            std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
            mutableCmd.push_back(L'\0');

            PROCESS_INFORMATION pi{};
            const DWORD creationFlags =
                CREATE_NO_WINDOW | (attrListReady ? EXTENDED_STARTUPINFO_PRESENT : 0u);
            const BOOL created = CreateProcessW(
                nullptr,
                mutableCmd.data(),
                nullptr,
                nullptr,
                TRUE,
                creationFlags,
                nullptr,
                nullptr,
                &siEx.StartupInfo,
                &pi
            );
            const DWORD createErr = created ? 0u : GetLastError();

            if (attrListReady && siEx.lpAttributeList != nullptr) {
                DeleteProcThreadAttributeList(siEx.lpAttributeList);
                siEx.lpAttributeList = nullptr;
            }

            // Immediately close parent copies of child-inherited handles before spawning any sibling process.
            CloseHandle(stdinRead);
            if (nulOut != INVALID_HANDLE_VALUE) {
                CloseHandle(nulOut);
            }

            if (!created) {
                CloseHandle(stdinWrite);
                BW_LOG_ERROR("Capture video: CreateProcessW(ffmpeg) failed (err=%lu)", static_cast<unsigned long>(createErr));
                return false;
            }

            CloseHandle(pi.hThread);
            hProcess_ = pi.hProcess;
            stdinWrite_ = stdinWrite;
            return true;
        } catch (...) {
            AbortAndClose();
            return false;
        }
    }

    bool WriteAll(const uint8_t* data, size_t byteCount) noexcept override {
        if (!stdinWrite_ || !data || byteCount == 0u) {
            return false;
        }
        size_t offset = 0u;
        while (offset < byteCount) {
            const DWORD chunk = static_cast<DWORD>(
                std::min<size_t>(byteCount - offset, 1024u * 1024u)
            );
            DWORD written = 0u;
            if (!WriteFile(stdinWrite_, data + offset, chunk, &written, nullptr) || written == 0u) {
                return false;
            }
            offset += static_cast<size_t>(written);
        }
        return true;
    }

    bool HasExited(DWORD waitMs = 0u) const noexcept override {
        if (!hProcess_) {
            return true;
        }
        return WaitForSingleObject(hProcess_, waitMs) == WAIT_OBJECT_0;
    }

    HANDLE WaitHandle() const noexcept override { return hProcess_; }

    void CloseStdin() noexcept override {
        if (stdinWrite_) {
            CloseHandle(stdinWrite_);
            stdinWrite_ = nullptr;
        }
    }

    void AbortAndClose() noexcept override {
        CloseStdin();
        if (hProcess_) {
            if (WaitForSingleObject(hProcess_, 500u) == WAIT_TIMEOUT) {
                TerminateProcess(hProcess_, 1u);
                WaitForSingleObject(hProcess_, 2000u);
            }
            CloseHandle(hProcess_);
            hProcess_ = nullptr;
        }
    }

    bool FinishAfterWait(DWORD& outExitCode, bool& outTimedOut) noexcept override {
        outExitCode = 1u;
        outTimedOut = false;
        if (!hProcess_) {
            return false;
        }
        if (WaitForSingleObject(hProcess_, 0u) == WAIT_TIMEOUT) {
            outTimedOut = true;
            BW_LOG_WARN("Capture video: ffmpeg finalization timed out; terminating child process");
            TerminateProcess(hProcess_, 1u);
            WaitForSingleObject(hProcess_, 2000u);
        }
        DWORD code = 1u;
        const BOOL gotCode = GetExitCodeProcess(hProcess_, &code);
        CloseHandle(hProcess_);
        hProcess_ = nullptr;
        if (!gotCode || outTimedOut || code == STILL_ACTIVE) {
            outExitCode = (gotCode && code != STILL_ACTIVE) ? code : 1u;
            return false;
        }
        outExitCode = code;
        return true;
    }

private:
    HANDLE hProcess_ = nullptr;
    HANDLE stdinWrite_ = nullptr;
};

bool AreBothEncoderProcessesAlive(
    const IVideoEncoderProcess& procA,
    const IVideoEncoderProcess& procB,
    DWORD waitMs
) noexcept {
    HANDLE hA = procA.WaitHandle();
    HANDLE hB = procB.WaitHandle();
    if (hA != nullptr && hB != nullptr) {
        return WaitBothHandlesAlive(hA, hB, waitMs);
    }
    return !procA.HasExited(waitMs) && !procB.HasExited(waitMs);
}

bool FinalizeDualEncoderProcesses(
    IVideoEncoderProcess& procA,
    IVideoEncoderProcess& procB,
    DWORD timeoutMs,
    DWORD& outExitA,
    DWORD& outExitB
) noexcept {
    outExitA = 1u;
    outExitB = 1u;
    procA.CloseStdin();
    procB.CloseStdin();

    HANDLE handles[2]{};
    DWORD count = 0u;
    if (HANDLE hA = procA.WaitHandle()) handles[count++] = hA;
    if (HANDLE hB = procB.WaitHandle()) handles[count++] = hB;

    if (count == 2u) {
        (void)WaitForMultipleObjects(2u, handles, TRUE, timeoutMs);
    } else if (count == 1u) {
        (void)WaitForSingleObject(handles[0], timeoutMs);
    }

    bool timedOutA = false;
    bool timedOutB = false;
    const bool okA = procA.FinishAfterWait(outExitA, timedOutA);
    const bool okB = procB.FinishAfterWait(outExitB, timedOutB);
    return okA && okB && !timedOutA && !timedOutB && (outExitA == 0u) && (outExitB == 0u);
}

struct ScopedAtomicDoneFlag {
    std::shared_ptr<std::atomic<bool>> flag;
    ~ScopedAtomicDoneFlag() noexcept {
        if (flag) {
            flag->store(true, std::memory_order_release);
        }
    }
};

} // namespace

// ---------------------------------------------------------------------------
// Capture Help Overlay Key Formatting & Content Helpers
// ---------------------------------------------------------------------------

std::wstring FormatCaptureVirtualKeyLabel(int vk) {
    if (vk >= VK_F1 && vk <= VK_F24) {
        return L"F" + std::to_wstring((vk - VK_F1) + 1);
    }
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        return std::wstring(1u, static_cast<wchar_t>(vk));
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return L"Num" + std::to_wstring(vk - VK_NUMPAD0);
    }
    switch (vk) {
        case VK_INSERT:   return L"Insert";
        case VK_DELETE:   return L"Delete";
        case VK_HOME:     return L"Home";
        case VK_END:      return L"End";
        case VK_PRIOR:    return L"PageUp";
        case VK_NEXT:     return L"PageDown";
        case VK_TAB:      return L"Tab";
        case VK_SPACE:    return L"Space";
        case VK_RETURN:   return L"Enter";
        case VK_ESCAPE:   return L"Esc";
        case VK_BACK:     return L"Backspace";
        case VK_PAUSE:    return L"Pause";
        case VK_SNAPSHOT: return L"PrintScreen";
        case VK_SCROLL:   return L"ScrollLock";
        case VK_OEM_3:    return L"~";
        default:          break;
    }
    return L"VK_" + std::to_wstring(vk);
}

std::vector<std::wstring> FormatCaptureHelpTelemetryLines(const CaptureHelpTelemetry& t) {
    auto bytesToMiB = [](uint64_t bytes) noexcept -> uint64_t {
        return (bytes / 1048576ull) + (((bytes & 1048575ull) >= 524288ull) ? 1ull : 0ull);
    };

    std::vector<std::wstring> lines;
    lines.reserve(4u);

    if (t.vasTotalBytes == 0u) {
        lines.push_back(L"VAS (32-bit): N/A");
    } else {
        lines.push_back(
            L"VAS (32-bit): " +
            std::to_wstring(bytesToMiB(t.vasUsedBytes)) +
            L" / " +
            std::to_wstring(bytesToMiB(t.vasTotalBytes)) +
            L" MB"
        );
    }

    lines.push_back(
        L"RAM: " +
        std::to_wstring(bytesToMiB(t.ramWorkingSetBytes)) +
        L" MB WS | " +
        std::to_wstring(bytesToMiB(t.ramPrivateBytes)) +
        L" MB Commit"
    );

    if (!t.vramAvailable || t.vramBudgetBytes == 0u) {
        lines.push_back(L"VRAM: N/A");
    } else {
        lines.push_back(
            L"VRAM: " +
            std::to_wstring(bytesToMiB(t.vramUsedBytes)) +
            L" / " +
            std::to_wstring(bytesToMiB(t.vramBudgetBytes)) +
            L" MB"
        );
    }

    lines.push_back(
        L"Cache: " +
        std::to_wstring(t.cachedTextures) +
        L" tex | " +
        std::to_wstring(t.cachedMeshes) +
        L" mesh | " +
        std::to_wstring(t.cacheClears) +
        L" clears"
    );

    return lines;
}

CaptureHelpOverlayContent BuildCaptureHelpOverlayLines(
    const Dx7CaptureConfig& cfg,
    const CaptureHelpTelemetry* telemetry
) {
    CaptureHelpOverlayContent content{};
    content.title = L"CAPTURE MODE HOTKEYS";
    content.rows = {
        {FormatCaptureVirtualKeyLabel(cfg.helpKey) + L" (hold)", L"Show this capture hotkey help"},
        {FormatCaptureVirtualKeyLabel(cfg.spawnVehicleKey), L"Spawn next vehicle at cursor (19 cyclic, SP mission)"},
        {FormatCaptureVirtualKeyLabel(cfg.toggleVanillaKey), L"Toggle live Vanilla / BW preview"},
        {FormatCaptureVirtualKeyLabel(cfg.screenshotKey), L"Capture Before / After 4K PNG pair"},
        {FormatCaptureVirtualKeyLabel(cfg.videoKey), L"Start / Stop synchronized A/B MP4 recording"},
    };
    if (telemetry != nullptr) {
        content.telemetryLines = FormatCaptureHelpTelemetryLines(*telemetry);
    }
    content.footer = L"F1-F12 game actions are suppressed in Capture mode (Alt+F4 works).";
    return content;
}

bool ShouldRefreshCaptureTelemetry(
    bool wasVisible,
    uint64_t lastSampleTickMs,
    uint64_t nowTickMs,
    uint64_t intervalMs
) noexcept {
    if (!wasVisible) {
        return true;
    }
    return (nowTickMs - lastSampleTickMs) >= intervalMs;
}

// ---------------------------------------------------------------------------
// Pure Video Dimension & FFmpeg Command-Line Helpers
// ---------------------------------------------------------------------------

void ComputeCaptureVideoDimensions(
    uint32_t srcW,
    uint32_t srcH,
    uint32_t targetMaxHeight,
    uint32_t& outW,
    uint32_t& outH
) noexcept {
    if (srcW == 0u || srcH == 0u) {
        outW = 0u;
        outH = 0u;
        return;
    }

    const uint32_t effectiveMaxH = (targetMaxHeight == 0u)
        ? srcH
        : std::max<uint32_t>(2u, targetMaxHeight);

    if (srcH <= effectiveMaxH) {
        outW = std::max<uint32_t>(2u, srcW & ~1u);
        outH = std::max<uint32_t>(2u, srcH & ~1u);
        return;
    }

    const uint32_t evenH = std::max<uint32_t>(2u, effectiveMaxH & ~1u);
    const double scaledW = (static_cast<double>(srcW) * static_cast<double>(evenH)) / static_cast<double>(srcH);
    const long long halfPairs = std::max<long long>(1, std::llround(scaledW * 0.5));
    outW = static_cast<uint32_t>(halfPairs * 2);
    outH = evenH;
}

std::wstring ResolveFfmpegExecutablePath(const Dx7CaptureConfig& cfg) {
    if (!cfg.ffmpegPath.empty()) {
        const DWORD attrs = GetFileAttributesW(cfg.ffmpegPath.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0u) {
            return cfg.ffmpegPath;
        }
    }
    return L"ffmpeg.exe";
}

std::wstring BuildFfmpegCommandLine(
    const std::wstring& ffmpegExe,
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    VideoEncoderMode encoderMode,
    const std::wstring& outputPath
) {
    const std::wstring exe = ffmpegExe.empty() ? L"ffmpeg.exe" : ffmpegExe;
    const uint32_t safeW = std::max<uint32_t>(2u, width & ~1u);
    const uint32_t safeH = std::max<uint32_t>(2u, height & ~1u);
    const uint32_t safeFps = std::clamp<uint32_t>(fps, 15u, 120u);

    wchar_t videoArgs[256]{};
    if (encoderMode == VideoEncoderMode::Nvenc) {
        std::swprintf(
            videoArgs,
            sizeof(videoArgs) / sizeof(videoArgs[0]),
            L" -y -hide_banner -loglevel warning -f rawvideo -pixel_format rgba -video_size %ux%u -framerate %u -i pipe:0"
            L" -c:v h264_nvenc -preset p4 -rc vbr -cq 16 -b:v 0 -pix_fmt yuv420p -movflags +faststart ",
            static_cast<unsigned>(safeW),
            static_cast<unsigned>(safeH),
            static_cast<unsigned>(safeFps)
        );
    } else {
        std::swprintf(
            videoArgs,
            sizeof(videoArgs) / sizeof(videoArgs[0]),
            L" -y -hide_banner -loglevel warning -f rawvideo -pixel_format rgba -video_size %ux%u -framerate %u -i pipe:0"
            L" -c:v libx264 -preset veryfast -crf 16 -pix_fmt yuv420p -movflags +faststart ",
            static_cast<unsigned>(safeW),
            static_cast<unsigned>(safeH),
            static_cast<unsigned>(safeFps)
        );
    }

    std::wstring cmd = QuoteWindowsCommandArg(exe);
    cmd.append(videoArgs);
    cmd.append(QuoteWindowsCommandArg(outputPath));
    return cmd;
}

bool WaitBothHandlesAlive(HANDLE handleA, HANDLE handleB, DWORD waitMs) noexcept {
    if (!handleA || !handleB) {
        return false;
    }
    HANDLE handles[2] = {handleA, handleB};
    const DWORD waitRes = WaitForMultipleObjects(2u, handles, FALSE, waitMs);
    return waitRes == WAIT_TIMEOUT;
}

// ---------------------------------------------------------------------------
// PairedFrameQueue
// ---------------------------------------------------------------------------

PairedFrameQueue::PairedFrameQueue(size_t capacity)
    : capacity_(std::max<size_t>(1u, capacity)) {}

void PairedFrameQueue::Reset(size_t newCapacity) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (newCapacity > 0u) {
        capacity_ = newCapacity;
    }
    closed_ = false;
    queue_.clear();
    freeBuffers_.clear();
    pushedPairs_ = 0u;
    poppedPairs_ = 0u;
    droppedPairs_ = 0u;
}

std::vector<uint8_t> PairedFrameQueue::AcquireBuffer(size_t byteCount) {
    std::vector<uint8_t> buf;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!freeBuffers_.empty()) {
            buf = std::move(freeBuffers_.back());
            freeBuffers_.pop_back();
        }
    }
    if (buf.size() != byteCount) {
        buf.resize(byteCount);
    }
    return buf;
}

void PairedFrameQueue::RecycleBuffer(std::vector<uint8_t>&& buf) noexcept {
    if (buf.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const size_t maxPooled = (capacity_ + 2u) * 2u;
    if (!closed_ && freeBuffers_.size() < maxPooled) {
        freeBuffers_.push_back(std::move(buf));
    }
}

void PairedFrameQueue::RecyclePairLocked(VideoFramePair& pair) noexcept {
    const size_t maxPooled = (capacity_ + 2u) * 2u;
    if (!closed_ && !pair.vanillaRgba.empty() && freeBuffers_.size() < maxPooled) {
        freeBuffers_.push_back(std::move(pair.vanillaRgba));
    }
    if (!closed_ && !pair.bwRgba.empty() && freeBuffers_.size() < maxPooled) {
        freeBuffers_.push_back(std::move(pair.bwRgba));
    }
}

bool PairedFrameQueue::Push(VideoFramePair&& pair) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_ || queue_.size() >= capacity_) {
            RecyclePairLocked(pair);
            ++droppedPairs_;
            return false;
        }
        queue_.push_back(std::move(pair));
        ++pushedPairs_;
    }
    notEmptyCv_.notify_one();
    return true;
}

bool PairedFrameQueue::PushWait(VideoFramePair&& pair, uint32_t timeoutMs) {
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!closed_ && queue_.size() >= capacity_ && timeoutMs > 0u) {
            notFullCv_.wait_for(
                lock,
                std::chrono::milliseconds(timeoutMs),
                [this]() { return closed_ || queue_.size() < capacity_; }
            );
        }
        if (closed_ || queue_.size() >= capacity_) {
            RecyclePairLocked(pair);
            ++droppedPairs_;
            return false;
        }
        queue_.push_back(std::move(pair));
        ++pushedPairs_;
    }
    notEmptyCv_.notify_one();
    return true;
}

bool PairedFrameQueue::PopWait(VideoFramePair& outPair) {
    {
        std::unique_lock<std::mutex> lock(mutex_);
        notEmptyCv_.wait(lock, [this]() {
            return closed_ || !queue_.empty();
        });
        if (queue_.empty()) {
            return false;
        }
        outPair = std::move(queue_.front());
        queue_.pop_front();
        ++poppedPairs_;
    }
    notFullCv_.notify_one();
    return true;
}

void PairedFrameQueue::Close() noexcept {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
    }
    notEmptyCv_.notify_all();
    notFullCv_.notify_all();
}

void PairedFrameQueue::ClearRemaining() noexcept {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        droppedPairs_ += static_cast<uint64_t>(queue_.size());
        queue_.clear();
        freeBuffers_.clear();
    }
    notFullCv_.notify_all();
}

PairedFrameQueueStats PairedFrameQueue::GetStats() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    PairedFrameQueueStats s{};
    s.capacity = capacity_;
    s.currentSize = queue_.size();
    s.pushedPairs = pushedPairs_;
    s.poppedPairs = poppedPairs_;
    s.droppedPairs = droppedPairs_;
    return s;
}

// ---------------------------------------------------------------------------
// WIC PNG Helpers
// ---------------------------------------------------------------------------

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
        helpOverlayHeld_.store(false, std::memory_order_release);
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
        // Hide level-triggered help overlay immediately on focus loss, and track edge-triggered
        // key states without triggering so returning focus while holding a key never misfires.
        helpOverlayHeld_.store(false, std::memory_order_release);
        prevToggleDown_ = toggleDown;
        prevScreenshotDown_ = shotDown;
        prevVideoDown_ = videoDown;
        return;
    }

    const bool helpDown = (GetAsyncKeyState(cfg.helpKey) & 0x8000) != 0;
    helpOverlayHeld_.store(helpDown, std::memory_order_release);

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
    pendingVideoToggle_.store(true, std::memory_order_release);
    BW_LOG_INFO("Capture: Dual video toggle requested");
}

bool Dx7CaptureController::IsHelpOverlayVisible(const Dx7CaptureConfig& cfg) const noexcept {
    return cfg.enabled && helpOverlayHeld_.load(std::memory_order_acquire);
}

bool Dx7CaptureController::IsLiveVanillaPreview(const Dx7CaptureConfig& cfg) const noexcept {
    return cfg.enabled && liveVanillaPreview_.load(std::memory_order_acquire);
}

bool Dx7CaptureController::IsVideoRecording(const Dx7CaptureConfig& cfg) const noexcept {
    return cfg.enabled && videoRecording_.load(std::memory_order_acquire);
}

bool Dx7CaptureController::HasPendingScreenshot(const Dx7CaptureConfig& cfg) const noexcept {
    return cfg.enabled && pendingScreenshot_.load(std::memory_order_acquire);
}

bool Dx7CaptureController::HasPendingDualPassCapture(const Dx7CaptureConfig& cfg) const noexcept {
    if (!cfg.enabled) {
        return false;
    }
    return pendingScreenshot_.load(std::memory_order_acquire) ||
           videoRecording_.load(std::memory_order_acquire);
}

void Dx7CaptureController::SetHelpOverlayHeld(bool held) noexcept {
    helpOverlayHeld_.store(held, std::memory_order_release);
}

void Dx7CaptureController::SetLiveVanillaPreview(bool enabled) noexcept {
    liveVanillaPreview_.store(enabled, std::memory_order_release);
}

void Dx7CaptureController::RequestScreenshot() noexcept {
    pendingScreenshot_.store(true, std::memory_order_release);
}

void Dx7CaptureController::ClearPendingScreenshot() noexcept {
    pendingScreenshot_.store(false, std::memory_order_release);
}

void Dx7CaptureController::RequestVideoToggle() noexcept {
    pendingVideoToggle_.store(true, std::memory_order_release);
}

bool Dx7CaptureController::ConsumePendingVideoToggle() noexcept {
    return pendingVideoToggle_.exchange(false, std::memory_order_acq_rel);
}

void Dx7CaptureController::ClearPendingVideoToggle() noexcept {
    pendingVideoToggle_.store(false, std::memory_order_release);
}

void Dx7CaptureController::SetVideoRecordingForTest(bool active) noexcept {
    videoRecording_.store(active, std::memory_order_release);
}

void Dx7CaptureController::SetVideoFrameSinkForTest(VideoFrameSinkFn sink) {
    std::lock_guard<std::mutex> lock(videoMutex_);
    videoTestSink_ = std::move(sink);
}

void Dx7CaptureController::SetVideoEncoderProcessFactoryForTest(VideoEncoderProcessFactoryFn factory) {
    std::lock_guard<std::mutex> lock(videoMutex_);
    videoProcessFactory_ = std::move(factory);
}

void Dx7CaptureController::SetForceAcquireBufferBadAllocOnStopForTest(bool force) noexcept {
    forceAcquireBufferBadAllocOnStop_.store(force, std::memory_order_release);
}

void Dx7CaptureController::SetNvencProbeTimingsForTest(
    DWORD launchCheckMs,
    DWORD firstFrameCheckMs,
    DWORD probeWindowMs
) noexcept {
    nvencLaunchCheckMs_.store(launchCheckMs, std::memory_order_release);
    nvencFirstFrameCheckMs_.store(firstFrameCheckMs, std::memory_order_release);
    nvencProbeWindowMs_.store(probeWindowMs, std::memory_order_release);
}

void Dx7CaptureController::TrackBackgroundThread(
    std::thread&& thread,
    std::shared_ptr<std::atomic<bool>> done
) noexcept {
    if (!thread.joinable()) {
        return;
    }
    try {
        std::lock_guard<std::mutex> lock(finalizerMutex_);
        PendingFinalizer entry{};
        entry.thread = std::move(thread);
        entry.done = std::move(done);
        finalizers_.push_back(std::move(entry));
    } catch (...) {
        // Never allow a joinable std::thread to unwind and invoke std::terminate().
        if (thread.joinable()) {
            try {
                thread.join();
            } catch (...) {
            }
        }
    }
}

void Dx7CaptureController::ReapCompletedVideoFinalizers() noexcept {
    std::vector<std::thread> readyToJoin;
    try {
        std::lock_guard<std::mutex> lock(finalizerMutex_);
        size_t writeIdx = 0u;
        for (size_t i = 0u; i < finalizers_.size(); ++i) {
            PendingFinalizer& entry = finalizers_[i];
            const bool isDone = !entry.done || entry.done->load(std::memory_order_acquire);
            if (isDone) {
                if (entry.thread.joinable()) {
                    readyToJoin.push_back(std::move(entry.thread));
                }
            } else {
                if (writeIdx != i) {
                    finalizers_[writeIdx] = std::move(entry);
                }
                ++writeIdx;
            }
        }
        finalizers_.resize(writeIdx);
    } catch (...) {
    }
    for (std::thread& t : readyToJoin) {
        if (t.joinable()) {
            try {
                t.join();
            } catch (...) {
            }
        }
    }
}

void Dx7CaptureController::WaitForPendingVideoFinalizations() noexcept {
    std::vector<PendingFinalizer> toJoin;
    try {
        std::lock_guard<std::mutex> lock(finalizerMutex_);
        toJoin.swap(finalizers_);
    } catch (...) {
    }
    for (PendingFinalizer& entry : toJoin) {
        if (entry.thread.joinable()) {
            try {
                entry.thread.join();
            } catch (...) {
            }
        }
    }
}

bool Dx7CaptureController::StartVideoRecording(
    D3D11Backend* backend,
    const Dx7CaptureConfig& cfg,
    uint32_t srcW,
    uint32_t srcH
) noexcept {
    std::thread staleThread;
    std::shared_ptr<std::atomic<bool>> staleDone;
    try {
        if (!cfg.enabled || !backend || backend->IsDeviceLost() || srcW == 0u || srcH == 0u) {
            return false;
        }
        if (!backend->AreCaptureDownsampleShadersReady()) {
            BW_LOG_ERROR("Capture video: downsample shaders unavailable");
            return false;
        }

        const uint32_t clampedMaxH = static_cast<uint32_t>(std::clamp(cfg.videoHeight, 480, 2160));
        uint32_t capW = 0u;
        uint32_t capH = 0u;
        ComputeCaptureVideoDimensions(srcW, srcH, clampedMaxH, capW, capH);
        if (capW < 2u || capH < 2u) {
            return false;
        }

        // Park any stale finished writer thread onto the managed finalizer list without blocking
        // caller locks (e.g. deviceMutex_ during OnBridgeBoundaryEvent).
        {
            std::lock_guard<std::mutex> lock(videoMutex_);
            if (videoSessionActive_) {
                return true;
            }
            if (videoWriterThread_.joinable()) {
                staleThread = std::move(videoWriterThread_);
                staleDone = std::move(videoWriterDone_);
            }
        }
        if (staleThread.joinable()) {
            TrackBackgroundThread(std::move(staleThread), std::move(staleDone));
        }

        // Reset and allocate 3-slot async staging ring before starting the writer thread.
        backend->ReleaseCaptureAsyncRing();
        if (!backend->EnsureCaptureAsyncRing(capW, capH)) {
            BW_LOG_ERROR("Capture video: failed allocating 3-slot async staging ring (%ux%u)",
                         static_cast<unsigned>(capW),
                         static_cast<unsigned>(capH));
            return false;
        }

        auto sessionQueue = std::make_shared<PairedFrameQueue>(PairedFrameQueue::kDefaultCapacity);
        auto writerDone = std::make_shared<std::atomic<bool>>(false);

        VideoSessionParams params{};
        params.outputDir = ResolveDx7CaptureOutputDir(cfg);
        params.ffmpegExe = ResolveFfmpegExecutablePath(cfg);
        FormatVideoPairPaths(params.outputDir, params.vanillaPath, params.bwPath);
        params.width = capW;
        params.height = capH;
        params.fps = static_cast<uint32_t>(std::clamp(cfg.videoFps, 15, 120));
        params.queue = sessionQueue;
        params.writerDone = writerDone;

        {
            std::lock_guard<std::mutex> lock(videoMutex_);
            if (videoSessionActive_) {
                return true;
            }
            params.testSink = videoTestSink_;
            params.processFactory = videoProcessFactory_;
            // Create the thread before flipping session flags so std::system_error leaves clean state.
            std::thread writer(&Dx7CaptureController::VideoWriterThreadMain, this, std::move(params));
            activeVideoQueue_ = std::move(sessionQueue);
            videoWriterDone_ = std::move(writerDone);
            videoCaptureW_ = capW;
            videoCaptureH_ = capH;
            videoSessionActive_ = true;
            videoRecording_.store(true, std::memory_order_release);
            videoWriterThread_ = std::move(writer);
        }

        {
            std::lock_guard<std::mutex> statLock(queueMutex_);
            ++stats_.videoSessionsStarted;
        }

        BW_LOG_INFO(
            "Capture: started dual video recording (%ux%u @ %u fps, source=%ux%u)",
            static_cast<unsigned>(capW),
            static_cast<unsigned>(capH),
            static_cast<unsigned>(std::clamp(cfg.videoFps, 15, 120)),
            static_cast<unsigned>(srcW),
            static_cast<unsigned>(srcH)
        );
        return true;
    } catch (const std::exception& e) {
        BW_LOG_ERROR("Capture: StartVideoRecording threw exception: %s", e.what());
        if (staleThread.joinable()) {
            TrackBackgroundThread(std::move(staleThread), std::move(staleDone));
        }
        videoRecording_.store(false, std::memory_order_release);
        return false;
    } catch (...) {
        BW_LOG_ERROR("Capture: StartVideoRecording threw unknown exception");
        if (staleThread.joinable()) {
            TrackBackgroundThread(std::move(staleThread), std::move(staleDone));
        }
        videoRecording_.store(false, std::memory_order_release);
        return false;
    }
}

std::thread Dx7CaptureController::BeginStopVideoRecording(D3D11Backend* backend) noexcept {
    // Declare toJoin and queue OUTSIDE try so throwing AcquireBuffer() / DrainNextCaptureVideoRingPair()
    // can NEVER unwind over a joinable std::thread and trigger std::terminate().
    std::thread toJoin;
    std::shared_ptr<PairedFrameQueue> queue;
    bool hadSession = false;
    uint32_t capW = 0u;
    uint32_t capH = 0u;

    try {
        {
            std::lock_guard<std::mutex> lock(videoMutex_);
            hadSession = videoSessionActive_;
            capW = videoCaptureW_;
            capH = videoCaptureH_;
            videoRecording_.store(false, std::memory_order_release);
            videoSessionActive_ = false;
            videoCaptureW_ = 0u;
            videoCaptureH_ = 0u;
            queue = std::move(activeVideoQueue_);
            videoWriterDone_.reset();
            if (!hadSession && !videoWriterThread_.joinable()) {
                return {};
            }
            toJoin = std::move(videoWriterThread_);
        }

        // Drain the remaining 1-2 in-flight slots from the 3-slot GPU staging ring in exact FIFO order
        // before closing the queue so the final frames are never clipped.
        if (hadSession && queue && backend != nullptr && !backend->IsDeviceLost() && capW >= 2u && capH >= 2u) {
            const size_t expectedBytes = static_cast<size_t>(capW) * static_cast<size_t>(capH) * 4u;
            uint32_t drainedCount = 0u;
            for (uint32_t i = 0u; i < D3D11Backend::kCaptureAsyncRingSize; ++i) {
                if (forceAcquireBufferBadAllocOnStop_.exchange(false, std::memory_order_acq_rel)) {
                    throw std::bad_alloc();
                }
                std::vector<uint8_t> bufA = queue->AcquireBuffer(expectedBytes);
                std::vector<uint8_t> bufB = queue->AcquireBuffer(expectedBytes);
                uint32_t rw = 0u;
                uint32_t rh = 0u;
                if (!backend->DrainNextCaptureVideoRingPair(bufA, bufB, rw, rh)) {
                    queue->RecycleBuffer(std::move(bufA));
                    queue->RecycleBuffer(std::move(bufB));
                    break;
                }
                if (rw == capW && rh == capH) {
                    VideoFramePair pair{};
                    pair.vanillaRgba = std::move(bufA);
                    pair.bwRgba = std::move(bufB);
                    pair.width = rw;
                    pair.height = rh;
                    if (queue->PushWait(std::move(pair), 500u)) {
                        std::lock_guard<std::mutex> statLock(queueMutex_);
                        ++stats_.videoPairsQueued;
                    } else {
                        std::lock_guard<std::mutex> statLock(queueMutex_);
                        ++stats_.videoPairsDropped;
                    }
                    ++drainedCount;
                } else {
                    queue->RecycleBuffer(std::move(bufA));
                    queue->RecycleBuffer(std::move(bufB));
                }
            }
            if (drainedCount > 0u) {
                BW_LOG_INFO("Capture video: drained %u in-flight staging ring slot(s)",
                            static_cast<unsigned>(drainedCount));
            }
        }
    } catch (const std::exception& e) {
        BW_LOG_ERROR("Capture: BeginStopVideoRecording caught exception: %s", e.what());
        videoRecording_.store(false, std::memory_order_release);
    } catch (...) {
        BW_LOG_ERROR("Capture: BeginStopVideoRecording caught unknown exception");
        videoRecording_.store(false, std::memory_order_release);
    }

    if (backend != nullptr && !backend->IsDeviceLost()) {
        backend->ReleaseCaptureAsyncRing();
    }
    if (queue) {
        queue->Close();
    }
    return toJoin;
}

void Dx7CaptureController::FinishStopVideoRecording(
    std::thread& writerThread,
    bool waitForFinalizers
) noexcept {
    if (writerThread.joinable()) {
        try {
            writerThread.join();
        } catch (const std::exception& e) {
            BW_LOG_ERROR("Capture: FinishStopVideoRecording join threw exception: %s", e.what());
        } catch (...) {
            BW_LOG_ERROR("Capture: FinishStopVideoRecording join threw unknown exception");
        }
    }
    if (waitForFinalizers) {
        WaitForPendingVideoFinalizations();
    } else {
        ReapCompletedVideoFinalizers();
    }
}

void Dx7CaptureController::StopVideoRecording(D3D11Backend* backend) noexcept {
    std::thread toJoin = BeginStopVideoRecording(backend);
    FinishStopVideoRecording(toJoin, /*waitForFinalizers=*/true);
}

bool Dx7CaptureController::ConsumeDualPassCaptureDemand(
    const Dx7CaptureConfig& cfg,
    bool& outWantScreenshot,
    bool& outWantVideoFrame,
    bool allowVideo
) noexcept {
    outWantScreenshot = false;
    outWantVideoFrame = false;
    if (!cfg.enabled) {
        return false;
    }
    outWantScreenshot = pendingScreenshot_.exchange(false, std::memory_order_acq_rel);
    outWantVideoFrame = allowVideo && videoRecording_.load(std::memory_order_acquire);
    return outWantScreenshot || outWantVideoFrame;
}

bool Dx7CaptureController::CaptureDualPassWorldEnd(
    D3D11Backend* backend,
    const Dx7CaptureConfig& cfg,
    ID3D11Texture2D* vanillaTex,
    ID3D11Texture2D* bwTex,
    bool wantScreenshot,
    bool wantVideoFrame,
    std::thread* outStoppedWriter
) noexcept {
    try {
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

        bool overallOk = true;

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
                overallOk = false;
            } else {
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

                bool pushedShot = false;
                {
                    std::lock_guard<std::mutex> lock(queueMutex_);
                    if (queue_.size() >= kMaxQueuedScreenshotPairs) {
                        ++stats_.screenshotsDropped;
                        BW_LOG_WARN("Capture: screenshot queue full (%zu pending); dropping capture pair", queue_.size());
                        overallOk = false;
                    } else {
                        EnsureWorkerStartedLocked();
                        queue_.push_back(std::move(job));
                        ++stats_.screenshotsQueued;
                        pushedShot = true;
                    }
                }
                if (pushedShot) {
                    queueCv_.notify_one();
                }
            }
        }

        if (wantVideoFrame) {
            bool sessionActive = false;
            uint32_t sessionW = 0u;
            uint32_t sessionH = 0u;
            std::shared_ptr<PairedFrameQueue> sessionQueue;
            {
                std::lock_guard<std::mutex> lock(videoMutex_);
                sessionActive = videoSessionActive_;
                sessionW = videoCaptureW_;
                sessionH = videoCaptureH_;
                sessionQueue = activeVideoQueue_;
            }

            if (sessionActive && sessionQueue && sessionW >= 2u && sessionH >= 2u) {
                D3D11_TEXTURE2D_DESC srcDesc{};
                vanillaTex->GetDesc(&srcDesc);
                const uint32_t clampedMaxH = static_cast<uint32_t>(std::clamp(cfg.videoHeight, 480, 2160));
                uint32_t targetW = 0u;
                uint32_t targetH = 0u;
                ComputeCaptureVideoDimensions(srcDesc.Width, srcDesc.Height, clampedMaxH, targetW, targetH);

                if (targetW != sessionW || targetH != sessionH) {
                    BW_LOG_WARN(
                        "Capture video: resolution changed mid-recording (%ux%u -> %ux%u); finalizing MP4 cleanly",
                        static_cast<unsigned>(sessionW),
                        static_cast<unsigned>(sessionH),
                        static_cast<unsigned>(targetW),
                        static_cast<unsigned>(targetH)
                    );
                    if (outStoppedWriter != nullptr) {
                        *outStoppedWriter = BeginStopVideoRecording(backend);
                    } else {
                        StopVideoRecording(backend);
                    }
                    return overallOk;
                }

                const size_t expectedBytes = static_cast<size_t>(sessionW) * static_cast<size_t>(sessionH) * 4u;
                std::vector<uint8_t> bufA = sessionQueue->AcquireBuffer(expectedBytes);
                std::vector<uint8_t> bufB = sessionQueue->AcquireBuffer(expectedBytes);
                bool hasReadback = false;

                if (!backend->SubmitCaptureVideoRingPair(
                        vanillaTex,
                        bwTex,
                        sessionW,
                        sessionH,
                        bufA,
                        bufB,
                        hasReadback)) {
                    sessionQueue->RecycleBuffer(std::move(bufA));
                    sessionQueue->RecycleBuffer(std::move(bufB));
                    BW_LOG_ERROR("Capture video: GPU downsample / staging ring submission failed");
                    overallOk = false;
                } else if (hasReadback) {
                    VideoFramePair pair{};
                    pair.vanillaRgba = std::move(bufA);
                    pair.bwRgba = std::move(bufB);
                    pair.width = sessionW;
                    pair.height = sessionH;
                    if (sessionQueue->Push(std::move(pair))) {
                        std::lock_guard<std::mutex> statLock(queueMutex_);
                        ++stats_.videoPairsQueued;
                    } else {
                        std::lock_guard<std::mutex> statLock(queueMutex_);
                        ++stats_.videoPairsDropped;
                    }
                } else {
                    // Pipeline priming frame (first 2 frames): recycle unused scratch buffers.
                    sessionQueue->RecycleBuffer(std::move(bufA));
                    sessionQueue->RecycleBuffer(std::move(bufB));
                }
            }
        }

        return overallOk;
    } catch (const std::exception& e) {
        BW_LOG_ERROR("Capture: CaptureDualPassWorldEnd threw exception: %s", e.what());
        return false;
    } catch (...) {
        BW_LOG_ERROR("Capture: CaptureDualPassWorldEnd threw unknown exception");
        return false;
    }
}

void Dx7CaptureController::GetLastSavedScreenshotPaths(
    std::wstring& outVanillaPath,
    std::wstring& outBwPath
) const {
    std::lock_guard<std::mutex> lock(queueMutex_);
    outVanillaPath = lastVanillaPath_;
    outBwPath = lastBwPath_;
}

void Dx7CaptureController::GetLastSavedVideoPaths(
    std::wstring& outVanillaPath,
    std::wstring& outBwPath
) const {
    std::lock_guard<std::mutex> lock(videoMutex_);
    outVanillaPath = lastVideoVanillaPath_;
    outBwPath = lastVideoBwPath_;
}

void Dx7CaptureController::WaitForPendingWrites() {
    std::unique_lock<std::mutex> lock(queueMutex_);
    idleCv_.wait(lock, [this]() {
        return queue_.empty() && !workerBusy_;
    });
}

void Dx7CaptureController::Shutdown() {
    helpOverlayHeld_.store(false, std::memory_order_release);
    StopVideoRecording(nullptr);
    WaitForPendingVideoFinalizations();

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
    try {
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
            try {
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
            } catch (const std::exception& e) {
                BW_LOG_ERROR("Capture worker: exception while writing PNG pair: %s", e.what());
                okA = false;
                okB = false;
            } catch (...) {
                BW_LOG_ERROR("Capture worker: unknown exception while writing PNG pair");
                okA = false;
                okB = false;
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
    } catch (const std::exception& e) {
        BW_LOG_ERROR("Capture worker: fatal exception in worker loop: %s", e.what());
        std::lock_guard<std::mutex> lock(queueMutex_);
        workerBusy_ = false;
        idleCv_.notify_all();
    } catch (...) {
        BW_LOG_ERROR("Capture worker: unknown fatal exception in worker loop");
        std::lock_guard<std::mutex> lock(queueMutex_);
        workerBusy_ = false;
        idleCv_.notify_all();
    }
}

bool Dx7CaptureController::LaunchManagedFinalizer(
    std::unique_ptr<IVideoEncoderProcess>& procA,
    std::unique_ptr<IVideoEncoderProcess>& procB,
    const VideoSessionParams& params,
    VideoEncoderMode activeMode,
    uint64_t writtenPairs,
    uint64_t droppedPairs
) noexcept {
    struct FinalizerJob {
        std::unique_ptr<IVideoEncoderProcess> procA;
        std::unique_ptr<IVideoEncoderProcess> procB;
        std::wstring vanillaPath;
        std::wstring bwPath;
        uint32_t width = 0u;
        uint32_t height = 0u;
        uint32_t fps = 60u;
        VideoEncoderMode activeMode = VideoEncoderMode::Nvenc;
        uint64_t writtenPairs = 0u;
        uint64_t droppedPairs = 0u;
        std::shared_ptr<std::atomic<bool>> doneFlag;
    };

    std::shared_ptr<FinalizerJob> job;
    try {
        job = std::make_shared<FinalizerJob>();
        job->vanillaPath = params.vanillaPath;
        job->bwPath = params.bwPath;
        job->width = params.width;
        job->height = params.height;
        job->fps = params.fps;
        job->activeMode = activeMode;
        job->writtenPairs = writtenPairs;
        job->droppedPairs = droppedPairs;
        job->doneFlag = std::make_shared<std::atomic<bool>>(false);
        job->procA = std::move(procA);
        job->procB = std::move(procB);

        std::thread finalizerThread(
            [this, job]() mutable {
                ScopedAtomicDoneFlag doneGuard{job->doneFlag};
                DWORD exitA = 1u;
                DWORD exitB = 1u;
                const bool clean = (job->procA && job->procB) && FinalizeDualEncoderProcesses(
                    *job->procA,
                    *job->procB,
                    kFfmpegFinalizeTimeoutMs,
                    exitA,
                    exitB
                );

                if (clean) {
                    BW_LOG_INFO(
                        "Capture video: finalized dual MP4 (%s, %ux%u @ %u fps, written=%llu pairs, dropped=%llu pairs, exitA=%lu, exitB=%lu): '%s' and '%s'",
                        EncoderModeName(job->activeMode),
                        static_cast<unsigned>(job->width),
                        static_cast<unsigned>(job->height),
                        static_cast<unsigned>(job->fps),
                        static_cast<unsigned long long>(job->writtenPairs),
                        static_cast<unsigned long long>(job->droppedPairs),
                        static_cast<unsigned long>(exitA),
                        static_cast<unsigned long>(exitB),
                        WideToUtf8LogString(job->vanillaPath).c_str(),
                        WideToUtf8LogString(job->bwPath).c_str()
                    );
                    if (job->writtenPairs > 0u) {
                        std::lock_guard<std::mutex> lock(videoMutex_);
                        lastVideoVanillaPath_ = job->vanillaPath;
                        lastVideoBwPath_ = job->bwPath;
                    }
                } else {
                    BW_LOG_WARN(
                        "Capture video: dual MP4 finalization did not exit cleanly (%s, %ux%u @ %u fps, written=%llu pairs, dropped=%llu pairs, exitA=%lu, exitB=%lu): '%s' and '%s'",
                        EncoderModeName(job->activeMode),
                        static_cast<unsigned>(job->width),
                        static_cast<unsigned>(job->height),
                        static_cast<unsigned>(job->fps),
                        static_cast<unsigned long long>(job->writtenPairs),
                        static_cast<unsigned long long>(job->droppedPairs),
                        static_cast<unsigned long>(exitA),
                        static_cast<unsigned long>(exitB),
                        WideToUtf8LogString(job->vanillaPath).c_str(),
                        WideToUtf8LogString(job->bwPath).c_str()
                    );
                }
            }
        );

        TrackBackgroundThread(std::move(finalizerThread), job->doneFlag);
        return true;
    } catch (const std::exception& e) {
        if (job) {
            if (!procA) procA = std::move(job->procA);
            if (!procB) procB = std::move(job->procB);
        }
        BW_LOG_WARN("Capture video: failed spawning async finalizer (%s); finalizing inline", e.what());
        return false;
    } catch (...) {
        if (job) {
            if (!procA) procA = std::move(job->procA);
            if (!procB) procB = std::move(job->procB);
        }
        BW_LOG_WARN("Capture video: failed spawning async finalizer; finalizing inline");
        return false;
    }
}

void Dx7CaptureController::VideoWriterThreadMain(VideoSessionParams params) {
    ScopedAtomicDoneFlag doneGuard{params.writerDone};

    uint64_t writtenPairs = 0u;
    uint64_t fallbackCount = 0u;
    bool finalizedCleanly = false;
    bool finalizerDispatched = false;
    VideoEncoderMode activeMode = VideoEncoderMode::Nvenc;

    std::shared_ptr<PairedFrameQueue> queue = params.queue;
    if (!queue) {
        return;
    }

    auto deactivateIfCurrentSession = [&]() noexcept {
        std::lock_guard<std::mutex> lock(videoMutex_);
        if (activeVideoQueue_ == queue) {
            videoRecording_.store(false, std::memory_order_release);
            videoSessionActive_ = false;
            videoCaptureW_ = 0u;
            videoCaptureH_ = 0u;
            activeVideoQueue_.reset();
        }
    };

    try {
        const size_t expectedBytes =
            static_cast<size_t>(params.width) * static_cast<size_t>(params.height) * 4u;

        // Test-sink path: exercises full GPU downsample + 3-slot staging ring + Locked-Pair queue
        // + stop drain without spawning external ffmpeg.exe child processes.
        if (params.testSink) {
            VideoFramePair pair{};
            while (queue->PopWait(pair)) {
                const bool sinkOk = params.testSink(pair);
                queue->RecycleBuffer(std::move(pair.vanillaRgba));
                queue->RecycleBuffer(std::move(pair.bwRgba));
                if (!sinkOk) {
                    deactivateIfCurrentSession();
                    queue->Close();
                    queue->ClearRemaining();
                    break;
                }
                ++writtenPairs;
            }
            finalizedCleanly = true;
        } else {
            // Wait for the first valid frame pair before creating files / launching ffmpeg
            // so a 0-frame cancel or immediate scene exit leaves no empty MP4 files behind.
            VideoFramePair firstPair{};
            bool haveFirstPair = false;
            while (queue->PopWait(firstPair)) {
                if (firstPair.width == params.width &&
                    firstPair.height == params.height &&
                    firstPair.vanillaRgba.size() == expectedBytes &&
                    firstPair.bwRgba.size() == expectedBytes) {
                    haveFirstPair = true;
                    break;
                }
                queue->RecycleBuffer(std::move(firstPair.vanillaRgba));
                queue->RecycleBuffer(std::move(firstPair.bwRgba));
            }

            if (!haveFirstPair) {
                BW_LOG_INFO("Capture video: recording stopped with 0 frame pairs (no MP4 written)");
                finalizedCleanly = true;
            } else {
                if (!params.outputDir.empty()) {
                    std::error_code ec;
                    std::filesystem::create_directories(std::filesystem::path(params.outputDir), ec);
                    if (ec) {
                        BW_LOG_ERROR(
                            "Capture video: failed to create output directory '%s' (err=%d)",
                            WideToUtf8LogString(params.outputDir).c_str(),
                            ec.value()
                        );
                        queue->RecycleBuffer(std::move(firstPair.vanillaRgba));
                        queue->RecycleBuffer(std::move(firstPair.bwRgba));
                        deactivateIfCurrentSession();
                        queue->Close();
                        queue->ClearRemaining();
                        return;
                    }
                }

                auto makeProcess = [&]() -> std::unique_ptr<IVideoEncoderProcess> {
                    if (params.processFactory) {
                        return params.processFactory();
                    }
                    return std::make_unique<FfmpegChildProcess>();
                };

                std::unique_ptr<IVideoEncoderProcess> procA;
                std::unique_ptr<IVideoEncoderProcess> procB;

                auto launchPair = [&](VideoEncoderMode mode) -> bool {
                    procA = makeProcess();
                    procB = makeProcess();
                    if (!procA || !procB) {
                        procA.reset();
                        procB.reset();
                        return false;
                    }
                    const std::wstring cmdA = BuildFfmpegCommandLine(
                        params.ffmpegExe,
                        params.width,
                        params.height,
                        params.fps,
                        mode,
                        params.vanillaPath
                    );
                    const std::wstring cmdB = BuildFfmpegCommandLine(
                        params.ffmpegExe,
                        params.width,
                        params.height,
                        params.fps,
                        mode,
                        params.bwPath
                    );
                    if (!procA->Launch(cmdA, mode, /*isBwStream=*/false)) {
                        procA->AbortAndClose();
                        return false;
                    }
                    if (!procB->Launch(cmdB, mode, /*isBwStream=*/true)) {
                        procA->AbortAndClose();
                        procB->AbortAndClose();
                        return false;
                    }
                    return true;
                };

                auto recycleRetained = [&](std::vector<VideoFramePair>& retained) noexcept {
                    for (VideoFramePair& rp : retained) {
                        queue->RecycleBuffer(std::move(rp.vanillaRgba));
                        queue->RecycleBuffer(std::move(rp.bwRgba));
                    }
                    retained.clear();
                };

                auto writePairToBoth = [&](const VideoFramePair& p) noexcept -> bool {
                    if (!procA || !procB) {
                        return false;
                    }
                    const bool okA = procA->WriteAll(p.vanillaRgba.data(), expectedBytes);
                    const bool okB = okA && procB->WriteAll(p.bwRgba.data(), expectedBytes);
                    return okA && okB;
                };

                const DWORD launchCheckMs = nvencLaunchCheckMs_.load(std::memory_order_acquire);
                const DWORD firstFrameCheckMs = nvencFirstFrameCheckMs_.load(std::memory_order_acquire);
                const DWORD probeWindowMs = nvencProbeWindowMs_.load(std::memory_order_acquire);

                // Retain initial frame pairs up to 48 MiB (always >= 1 pair, capped at 8 pairs)
                // during the NVENC startup probe window so late procA or procB rejection cleanly
                // restarts BOTH streams on libx264 with zero lost or drifted frames.
                constexpr size_t kMaxRetainedPairs = 8u;
                constexpr size_t kMaxRetainedBytes = 48u * 1024u * 1024u;
                const size_t pairBytes = expectedBytes * 2u;

                std::vector<VideoFramePair> retainedPairs;
                retainedPairs.push_back(std::move(firstPair));

                auto fallbackToLibx264AndReplay = [&]() -> bool {
                    if (procA) procA->AbortAndClose();
                    if (procB) procB->AbortAndClose();
                    ++fallbackCount;
                    BW_LOG_WARN(
                        "Capture video: h264_nvenc unavailable or exited during startup; restarting both streams with libx264 (replaying %zu frame pair(s))",
                        retainedPairs.size()
                    );
                    activeMode = VideoEncoderMode::Libx264;
                    if (!launchPair(activeMode) ||
                        !AreBothEncoderProcessesAlive(*procA, *procB, launchCheckMs)) {
                        return false;
                    }
                    for (const VideoFramePair& rp : retainedPairs) {
                        if (!writePairToBoth(rp) || !AreBothEncoderProcessesAlive(*procA, *procB, 0u)) {
                            return false;
                        }
                    }
                    return true;
                };

                activeMode = VideoEncoderMode::Nvenc;
                bool nvencProbePending = true;
                auto nvencStartClock = std::chrono::steady_clock::now();

                bool startupOk = launchPair(activeMode) &&
                    AreBothEncoderProcessesAlive(*procA, *procB, launchCheckMs);
                if (startupOk) {
                    const bool wrote0 = writePairToBoth(retainedPairs[0]);
                    if (!wrote0 || !AreBothEncoderProcessesAlive(*procA, *procB, firstFrameCheckMs)) {
                        startupOk = false;
                    }
                }

                if (!startupOk) {
                    nvencProbePending = false;
                    startupOk = fallbackToLibx264AndReplay();
                    recycleRetained(retainedPairs);
                }

                if (!startupOk) {
                    recycleRetained(retainedPairs);
                    if (procA) procA->AbortAndClose();
                    if (procB) procB->AbortAndClose();
                    BW_LOG_ERROR(
                        "Capture video: failed to launch/write ffmpeg.exe ('%s') for both h264_nvenc and libx264",
                        WideToUtf8LogString(params.ffmpegExe).c_str()
                    );
                    deactivateIfCurrentSession();
                    queue->Close();
                    queue->ClearRemaining();
                    {
                        std::lock_guard<std::mutex> statLock(queueMutex_);
                        stats_.videoEncoderFallbacks += fallbackCount;
                    }
                    return;
                }

                writtenPairs = 1u;

                bool aborted = false;
                VideoFramePair pair{};
                while (queue->PopWait(pair)) {
                    if (pair.width != params.width ||
                        pair.height != params.height ||
                        pair.vanillaRgba.size() != expectedBytes ||
                        pair.bwRgba.size() != expectedBytes) {
                        queue->RecycleBuffer(std::move(pair.vanillaRgba));
                        queue->RecycleBuffer(std::move(pair.bwRgba));
                        continue;
                    }

                    if (nvencProbePending) {
                        const auto elapsedMs = static_cast<DWORD>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - nvencStartClock
                            ).count()
                        );
                        const bool canRetainMore =
                            (retainedPairs.size() < kMaxRetainedPairs) &&
                            ((retainedPairs.size() + 1u) * pairBytes <= kMaxRetainedBytes);

                        if (!AreBothEncoderProcessesAlive(*procA, *procB, 0u)) {
                            retainedPairs.push_back(std::move(pair));
                            nvencProbePending = false;
                            const bool recovered = fallbackToLibx264AndReplay();
                            recycleRetained(retainedPairs);
                            if (!recovered) {
                                BW_LOG_ERROR(
                                    "Capture video: libx264 fallback failed after NVENC exit (written=%llu); aborting both streams",
                                    static_cast<unsigned long long>(writtenPairs)
                                );
                                if (procA) procA->AbortAndClose();
                                if (procB) procB->AbortAndClose();
                                deactivateIfCurrentSession();
                                queue->Close();
                                queue->ClearRemaining();
                                aborted = true;
                                break;
                            }
                            ++writtenPairs;
                            continue;
                        }

                        if (!canRetainMore || elapsedMs >= probeWindowMs) {
                            // Confirm BOTH processes are still alive before releasing retained frames.
                            if (!AreBothEncoderProcessesAlive(*procA, *procB, launchCheckMs)) {
                                retainedPairs.push_back(std::move(pair));
                                nvencProbePending = false;
                                const bool recovered = fallbackToLibx264AndReplay();
                                recycleRetained(retainedPairs);
                                if (!recovered) {
                                    BW_LOG_ERROR(
                                        "Capture video: libx264 fallback failed at NVENC confirmation (written=%llu); aborting both streams",
                                        static_cast<unsigned long long>(writtenPairs)
                                    );
                                    if (procA) procA->AbortAndClose();
                                    if (procB) procB->AbortAndClose();
                                    deactivateIfCurrentSession();
                                    queue->Close();
                                    queue->ClearRemaining();
                                    aborted = true;
                                    break;
                                }
                                ++writtenPairs;
                                continue;
                            }
                            nvencProbePending = false;
                            recycleRetained(retainedPairs);
                        } else {
                            const bool wroteOk = writePairToBoth(pair) &&
                                AreBothEncoderProcessesAlive(*procA, *procB, 0u);
                            retainedPairs.push_back(std::move(pair));
                            if (!wroteOk) {
                                nvencProbePending = false;
                                const bool recovered = fallbackToLibx264AndReplay();
                                recycleRetained(retainedPairs);
                                if (!recovered) {
                                    BW_LOG_ERROR(
                                        "Capture video: libx264 fallback failed after NVENC pipe error (written=%llu); aborting both streams",
                                        static_cast<unsigned long long>(writtenPairs)
                                    );
                                    if (procA) procA->AbortAndClose();
                                    if (procB) procB->AbortAndClose();
                                    deactivateIfCurrentSession();
                                    queue->Close();
                                    queue->ClearRemaining();
                                    aborted = true;
                                    break;
                                }
                            }
                            ++writtenPairs;
                            continue;
                        }
                    }

                    const bool okWrite = writePairToBoth(pair);
                    queue->RecycleBuffer(std::move(pair.vanillaRgba));
                    queue->RecycleBuffer(std::move(pair.bwRgba));

                    if (!okWrite) {
                        BW_LOG_ERROR(
                            "Capture video: ffmpeg pipe write failed (%s, written=%llu); aborting both streams",
                            EncoderModeName(activeMode),
                            static_cast<unsigned long long>(writtenPairs)
                        );
                        if (procA) procA->AbortAndClose();
                        if (procB) procB->AbortAndClose();
                        deactivateIfCurrentSession();
                        queue->Close();
                        queue->ClearRemaining();
                        aborted = true;
                        break;
                    }

                    ++writtenPairs;
                }

                if (!aborted) {
                    const PairedFrameQueueStats qStats = queue->GetStats();
                    if (nvencProbePending) {
                        // Short clip stopped during NVENC startup window: finalize inline so if
                        // either NVENC process exits non-zero, we replay retained frames on libx264.
                        DWORD exitA = 1u;
                        DWORD exitB = 1u;
                        bool clean = FinalizeDualEncoderProcesses(
                            *procA,
                            *procB,
                            kFfmpegFinalizeTimeoutMs,
                            exitA,
                            exitB
                        );
                        if (!clean && !retainedPairs.empty()) {
                            const bool recovered = fallbackToLibx264AndReplay();
                            recycleRetained(retainedPairs);
                            if (recovered) {
                                clean = FinalizeDualEncoderProcesses(
                                    *procA,
                                    *procB,
                                    kFfmpegFinalizeTimeoutMs,
                                    exitA,
                                    exitB
                                );
                            } else {
                                if (procA) procA->AbortAndClose();
                                if (procB) procB->AbortAndClose();
                                exitA = 1u;
                                exitB = 1u;
                                clean = false;
                            }
                        } else {
                            recycleRetained(retainedPairs);
                        }
                        finalizedCleanly = clean;
                        if (clean) {
                            BW_LOG_INFO(
                                "Capture video: finalized dual MP4 (%s, %ux%u @ %u fps, written=%llu pairs, dropped=%llu pairs, exitA=%lu, exitB=%lu): '%s' and '%s'",
                                EncoderModeName(activeMode),
                                static_cast<unsigned>(params.width),
                                static_cast<unsigned>(params.height),
                                static_cast<unsigned>(params.fps),
                                static_cast<unsigned long long>(writtenPairs),
                                static_cast<unsigned long long>(qStats.droppedPairs),
                                static_cast<unsigned long>(exitA),
                                static_cast<unsigned long>(exitB),
                                WideToUtf8LogString(params.vanillaPath).c_str(),
                                WideToUtf8LogString(params.bwPath).c_str()
                            );
                        } else {
                            BW_LOG_WARN(
                                "Capture video: dual MP4 finalization did not exit cleanly (%s, %ux%u @ %u fps, written=%llu pairs, dropped=%llu pairs, exitA=%lu, exitB=%lu): '%s' and '%s'",
                                EncoderModeName(activeMode),
                                static_cast<unsigned>(params.width),
                                static_cast<unsigned>(params.height),
                                static_cast<unsigned>(params.fps),
                                static_cast<unsigned long long>(writtenPairs),
                                static_cast<unsigned long long>(qStats.droppedPairs),
                                static_cast<unsigned long>(exitA),
                                static_cast<unsigned long>(exitB),
                                WideToUtf8LogString(params.vanillaPath).c_str(),
                                WideToUtf8LogString(params.bwPath).c_str()
                            );
                        }
                    } else {
                        recycleRetained(retainedPairs);
                        // Long clip with confirmed encoder: close stdin immediately and hand off
                        // slow -movflags +faststart moov relocation to a managed background finalizer
                        // so stopping recording never stalls the game render thread.
                        procA->CloseStdin();
                        procB->CloseStdin();
                        finalizerDispatched = LaunchManagedFinalizer(
                            procA,
                            procB,
                            params,
                            activeMode,
                            writtenPairs,
                            qStats.droppedPairs
                        );
                        if (!finalizerDispatched && procA && procB) {
                            DWORD exitA = 1u;
                            DWORD exitB = 1u;
                            finalizedCleanly = FinalizeDualEncoderProcesses(
                                *procA,
                                *procB,
                                kFfmpegFinalizeTimeoutMs,
                                exitA,
                                exitB
                            );
                        }
                    }
                } else {
                    recycleRetained(retainedPairs);
                }
            }
        }
    } catch (const std::exception& e) {
        BW_LOG_ERROR("Capture video worker: exception: %s", e.what());
        deactivateIfCurrentSession();
        queue->Close();
        queue->ClearRemaining();
    } catch (...) {
        BW_LOG_ERROR("Capture video worker: unknown exception");
        deactivateIfCurrentSession();
        queue->Close();
        queue->ClearRemaining();
    }

    {
        std::lock_guard<std::mutex> lock(videoMutex_);
        if (!finalizerDispatched && finalizedCleanly && writtenPairs > 0u) {
            lastVideoVanillaPath_ = params.vanillaPath;
            lastVideoBwPath_ = params.bwPath;
        }
        if (activeVideoQueue_ == queue) {
            videoRecording_.store(false, std::memory_order_release);
            videoSessionActive_ = false;
            videoCaptureW_ = 0u;
            videoCaptureH_ = 0u;
            activeVideoQueue_.reset();
        }
    }
    {
        std::lock_guard<std::mutex> statLock(queueMutex_);
        stats_.videoPairsWritten += writtenPairs;
        stats_.videoEncoderFallbacks += fallbackCount;
    }
}

} // namespace bw::dx7
