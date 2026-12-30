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
class FfmpegChildProcess final {
public:
    FfmpegChildProcess() = default;
    ~FfmpegChildProcess() { AbortAndClose(); }

    FfmpegChildProcess(const FfmpegChildProcess&) = delete;
    FfmpegChildProcess& operator=(const FfmpegChildProcess&) = delete;

    bool Launch(const std::wstring& cmdLine) noexcept {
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
    }

    bool WriteAll(const uint8_t* data, size_t byteCount) noexcept {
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

    bool HasExited(DWORD waitMs = 0u) const noexcept {
        if (!hProcess_) {
            return true;
        }
        return WaitForSingleObject(hProcess_, waitMs) == WAIT_OBJECT_0;
    }

    void CloseStdin() noexcept {
        if (stdinWrite_) {
            CloseHandle(stdinWrite_);
            stdinWrite_ = nullptr;
        }
    }

    HANDLE ProcessHandle() const noexcept { return hProcess_; }

    void AbortAndClose() noexcept {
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

    DWORD FinishAfterWait() noexcept {
        DWORD exitCode = 0u;
        if (hProcess_) {
            if (WaitForSingleObject(hProcess_, 0u) == WAIT_TIMEOUT) {
                BW_LOG_WARN("Capture video: ffmpeg finalization timed out; terminating child process");
                TerminateProcess(hProcess_, 1u);
                WaitForSingleObject(hProcess_, 2000u);
            }
            GetExitCodeProcess(hProcess_, &exitCode);
            CloseHandle(hProcess_);
            hProcess_ = nullptr;
        }
        return exitCode;
    }

private:
    HANDLE hProcess_ = nullptr;
    HANDLE stdinWrite_ = nullptr;
};

void FinalizeDualFfmpegProcesses(
    FfmpegChildProcess& procA,
    FfmpegChildProcess& procB,
    DWORD timeoutMs,
    DWORD& outExitA,
    DWORD& outExitB
) noexcept {
    procA.CloseStdin();
    procB.CloseStdin();

    HANDLE handles[2]{};
    DWORD count = 0u;
    if (procA.ProcessHandle()) handles[count++] = procA.ProcessHandle();
    if (procB.ProcessHandle()) handles[count++] = procB.ProcessHandle();

    if (count > 0u) {
        (void)WaitForMultipleObjects(count, handles, TRUE, timeoutMs);
    }

    outExitA = procA.FinishAfterWait();
    outExitB = procB.FinishAfterWait();
}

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

bool Dx7CaptureController::StartVideoRecording(
    D3D11Backend* backend,
    const Dx7CaptureConfig& cfg,
    uint32_t srcW,
    uint32_t srcH
) noexcept {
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

        // Join any stale finished writer thread before starting a new session.
        std::thread staleThread;
        {
            std::lock_guard<std::mutex> lock(videoMutex_);
            if (videoSessionActive_) {
                return true;
            }
            if (videoWriterThread_.joinable()) {
                staleThread = std::move(videoWriterThread_);
            }
        }
        if (staleThread.joinable()) {
            staleThread.join();
        }

        // Reset and allocate 3-slot async staging ring before starting the writer thread.
        backend->ReleaseCaptureAsyncRing();
        if (!backend->EnsureCaptureAsyncRing(capW, capH)) {
            BW_LOG_ERROR("Capture video: failed allocating 3-slot async staging ring (%ux%u)",
                         static_cast<unsigned>(capW),
                         static_cast<unsigned>(capH));
            return false;
        }

        VideoSessionParams params{};
        params.outputDir = ResolveDx7CaptureOutputDir(cfg);
        params.ffmpegExe = ResolveFfmpegExecutablePath(cfg);
        FormatVideoPairPaths(params.outputDir, params.vanillaPath, params.bwPath);
        params.width = capW;
        params.height = capH;
        params.fps = static_cast<uint32_t>(std::clamp(cfg.videoFps, 15, 120));

        {
            std::lock_guard<std::mutex> lock(videoMutex_);
            if (videoSessionActive_) {
                return true;
            }
            params.testSink = videoTestSink_;
            videoQueue_.Reset(PairedFrameQueue::kDefaultCapacity);
            videoCaptureW_ = capW;
            videoCaptureH_ = capH;
            videoSessionActive_ = true;
            videoRecording_.store(true, std::memory_order_release);
            videoWriterThread_ = std::thread(&Dx7CaptureController::VideoWriterThreadMain, this, std::move(params));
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
        videoRecording_.store(false, std::memory_order_release);
        return false;
    } catch (...) {
        BW_LOG_ERROR("Capture: StartVideoRecording threw unknown exception");
        videoRecording_.store(false, std::memory_order_release);
        return false;
    }
}

void Dx7CaptureController::StopVideoRecording(D3D11Backend* backend) noexcept {
    try {
        bool hadSession = false;
        uint32_t capW = 0u;
        uint32_t capH = 0u;
        std::thread toJoin;

        {
            std::lock_guard<std::mutex> lock(videoMutex_);
            hadSession = videoSessionActive_;
            capW = videoCaptureW_;
            capH = videoCaptureH_;
            videoRecording_.store(false, std::memory_order_release);
            videoSessionActive_ = false;
            if (!hadSession && !videoWriterThread_.joinable()) {
                return;
            }
            toJoin = std::move(videoWriterThread_);
        }

        // Drain the remaining 1-2 in-flight slots from the 3-slot GPU staging ring in exact FIFO order
        // before closing the queue so the final frames are never clipped.
        if (hadSession && backend != nullptr && !backend->IsDeviceLost() && capW >= 2u && capH >= 2u) {
            const size_t expectedBytes = static_cast<size_t>(capW) * static_cast<size_t>(capH) * 4u;
            uint32_t drainedCount = 0u;
            for (uint32_t i = 0u; i < D3D11Backend::kCaptureAsyncRingSize; ++i) {
                std::vector<uint8_t> bufA = videoQueue_.AcquireBuffer(expectedBytes);
                std::vector<uint8_t> bufB = videoQueue_.AcquireBuffer(expectedBytes);
                uint32_t rw = 0u;
                uint32_t rh = 0u;
                if (!backend->DrainNextCaptureVideoRingPair(bufA, bufB, rw, rh)) {
                    videoQueue_.RecycleBuffer(std::move(bufA));
                    videoQueue_.RecycleBuffer(std::move(bufB));
                    break;
                }
                if (rw == capW && rh == capH) {
                    VideoFramePair pair{};
                    pair.vanillaRgba = std::move(bufA);
                    pair.bwRgba = std::move(bufB);
                    pair.width = rw;
                    pair.height = rh;
                    if (videoQueue_.PushWait(std::move(pair), 500u)) {
                        std::lock_guard<std::mutex> statLock(queueMutex_);
                        ++stats_.videoPairsQueued;
                    } else {
                        std::lock_guard<std::mutex> statLock(queueMutex_);
                        ++stats_.videoPairsDropped;
                    }
                    ++drainedCount;
                } else {
                    videoQueue_.RecycleBuffer(std::move(bufA));
                    videoQueue_.RecycleBuffer(std::move(bufB));
                }
            }
            if (drainedCount > 0u) {
                BW_LOG_INFO("Capture video: drained %u in-flight staging ring slot(s)",
                            static_cast<unsigned>(drainedCount));
            }
            backend->ReleaseCaptureAsyncRing();
        } else if (backend != nullptr && !backend->IsDeviceLost()) {
            backend->ReleaseCaptureAsyncRing();
        }

        videoQueue_.Close();
        if (toJoin.joinable()) {
            toJoin.join();
        }

        {
            std::lock_guard<std::mutex> lock(videoMutex_);
            videoCaptureW_ = 0u;
            videoCaptureH_ = 0u;
            videoQueue_.ClearRemaining();
        }
    } catch (const std::exception& e) {
        BW_LOG_ERROR("Capture: StopVideoRecording threw exception: %s", e.what());
        videoRecording_.store(false, std::memory_order_release);
        videoQueue_.Close();
    } catch (...) {
        BW_LOG_ERROR("Capture: StopVideoRecording threw unknown exception");
        videoRecording_.store(false, std::memory_order_release);
        videoQueue_.Close();
    }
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
    bool wantVideoFrame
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
            {
                std::lock_guard<std::mutex> lock(videoMutex_);
                sessionActive = videoSessionActive_;
                sessionW = videoCaptureW_;
                sessionH = videoCaptureH_;
            }

            if (sessionActive && sessionW >= 2u && sessionH >= 2u) {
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
                    StopVideoRecording(backend);
                    return overallOk;
                }

                const size_t expectedBytes = static_cast<size_t>(sessionW) * static_cast<size_t>(sessionH) * 4u;
                std::vector<uint8_t> bufA = videoQueue_.AcquireBuffer(expectedBytes);
                std::vector<uint8_t> bufB = videoQueue_.AcquireBuffer(expectedBytes);
                bool hasReadback = false;

                if (!backend->SubmitCaptureVideoRingPair(
                        vanillaTex,
                        bwTex,
                        sessionW,
                        sessionH,
                        bufA,
                        bufB,
                        hasReadback)) {
                    videoQueue_.RecycleBuffer(std::move(bufA));
                    videoQueue_.RecycleBuffer(std::move(bufB));
                    BW_LOG_ERROR("Capture video: GPU downsample / staging ring submission failed");
                    overallOk = false;
                } else if (hasReadback) {
                    VideoFramePair pair{};
                    pair.vanillaRgba = std::move(bufA);
                    pair.bwRgba = std::move(bufB);
                    pair.width = sessionW;
                    pair.height = sessionH;
                    if (videoQueue_.Push(std::move(pair))) {
                        std::lock_guard<std::mutex> statLock(queueMutex_);
                        ++stats_.videoPairsQueued;
                    } else {
                        std::lock_guard<std::mutex> statLock(queueMutex_);
                        ++stats_.videoPairsDropped;
                    }
                } else {
                    // Pipeline priming frame (first 2 frames): recycle unused scratch buffers.
                    videoQueue_.RecycleBuffer(std::move(bufA));
                    videoQueue_.RecycleBuffer(std::move(bufB));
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

void Dx7CaptureController::VideoWriterThreadMain(VideoSessionParams params) {
    uint64_t writtenPairs = 0u;
    uint64_t fallbackCount = 0u;
    bool finalizedCleanly = false;
    VideoEncoderMode activeMode = VideoEncoderMode::Nvenc;

    try {
        const size_t expectedBytes =
            static_cast<size_t>(params.width) * static_cast<size_t>(params.height) * 4u;

        // Test-sink path: exercises full GPU downsample + 3-slot staging ring + Locked-Pair queue
        // + stop drain without spawning external ffmpeg.exe child processes.
        if (params.testSink) {
            VideoFramePair pair{};
            while (videoQueue_.PopWait(pair)) {
                const bool sinkOk = params.testSink(pair);
                videoQueue_.RecycleBuffer(std::move(pair.vanillaRgba));
                videoQueue_.RecycleBuffer(std::move(pair.bwRgba));
                if (!sinkOk) {
                    videoRecording_.store(false, std::memory_order_release);
                    videoQueue_.Close();
                    videoQueue_.ClearRemaining();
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
            while (videoQueue_.PopWait(firstPair)) {
                if (firstPair.width == params.width &&
                    firstPair.height == params.height &&
                    firstPair.vanillaRgba.size() == expectedBytes &&
                    firstPair.bwRgba.size() == expectedBytes) {
                    haveFirstPair = true;
                    break;
                }
                videoQueue_.RecycleBuffer(std::move(firstPair.vanillaRgba));
                videoQueue_.RecycleBuffer(std::move(firstPair.bwRgba));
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
                        videoQueue_.RecycleBuffer(std::move(firstPair.vanillaRgba));
                        videoQueue_.RecycleBuffer(std::move(firstPair.bwRgba));
                        videoRecording_.store(false, std::memory_order_release);
                        videoQueue_.Close();
                        videoQueue_.ClearRemaining();
                        {
                            std::lock_guard<std::mutex> lock(videoMutex_);
                            videoSessionActive_ = false;
                        }
                        return;
                    }
                }

                FfmpegChildProcess procA;
                FfmpegChildProcess procB;

                auto launchPair = [&](VideoEncoderMode mode) -> bool {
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
                    if (!procA.Launch(cmdA)) {
                        procA.AbortAndClose();
                        return false;
                    }
                    if (!procB.Launch(cmdB)) {
                        procA.AbortAndClose();
                        procB.AbortAndClose();
                        return false;
                    }
                    return true;
                };

                auto bothAlive = [&](DWORD waitMs) -> bool {
                    return !procA.HasExited(waitMs) && !procB.HasExited(0u);
                };

                // Primary encoder: h264_nvenc. If NVENC fails to start or exits on the first frame,
                // restart BOTH streams with libx264 and rewrite frame 0 to preserve 100% pair sync.
                activeMode = VideoEncoderMode::Nvenc;
                bool firstPairOk = launchPair(activeMode) && bothAlive(25u);
                if (firstPairOk) {
                    const bool okA = procA.WriteAll(firstPair.vanillaRgba.data(), expectedBytes);
                    const bool okB = okA && procB.WriteAll(firstPair.bwRgba.data(), expectedBytes);
                    if (!okA || !okB || !bothAlive(50u)) {
                        firstPairOk = false;
                    }
                }

                if (!firstPairOk) {
                    procA.AbortAndClose();
                    procB.AbortAndClose();
                    ++fallbackCount;
                    BW_LOG_WARN("Capture video: h264_nvenc unavailable or exited on first frame; restarting both streams with libx264");
                    activeMode = VideoEncoderMode::Libx264;
                    if (launchPair(activeMode)) {
                        const bool okA = procA.WriteAll(firstPair.vanillaRgba.data(), expectedBytes);
                        const bool okB = okA && procB.WriteAll(firstPair.bwRgba.data(), expectedBytes);
                        firstPairOk = okA && okB;
                    }
                }

                videoQueue_.RecycleBuffer(std::move(firstPair.vanillaRgba));
                videoQueue_.RecycleBuffer(std::move(firstPair.bwRgba));

                if (!firstPairOk) {
                    procA.AbortAndClose();
                    procB.AbortAndClose();
                    BW_LOG_ERROR(
                        "Capture video: failed to launch/write ffmpeg.exe ('%s') for both h264_nvenc and libx264",
                        WideToUtf8LogString(params.ffmpegExe).c_str()
                    );
                    videoRecording_.store(false, std::memory_order_release);
                    videoQueue_.Close();
                    videoQueue_.ClearRemaining();
                    {
                        std::lock_guard<std::mutex> lock(videoMutex_);
                        videoSessionActive_ = false;
                    }
                    {
                        std::lock_guard<std::mutex> statLock(queueMutex_);
                        stats_.videoEncoderFallbacks += fallbackCount;
                    }
                    return;
                }

                writtenPairs = 1u;

                bool aborted = false;
                VideoFramePair pair{};
                while (videoQueue_.PopWait(pair)) {
                    if (pair.width != params.width ||
                        pair.height != params.height ||
                        pair.vanillaRgba.size() != expectedBytes ||
                        pair.bwRgba.size() != expectedBytes) {
                        videoQueue_.RecycleBuffer(std::move(pair.vanillaRgba));
                        videoQueue_.RecycleBuffer(std::move(pair.bwRgba));
                        continue;
                    }

                    const bool okA = procA.WriteAll(pair.vanillaRgba.data(), expectedBytes);
                    const bool okB = okA && procB.WriteAll(pair.bwRgba.data(), expectedBytes);

                    videoQueue_.RecycleBuffer(std::move(pair.vanillaRgba));
                    videoQueue_.RecycleBuffer(std::move(pair.bwRgba));

                    if (!okA || !okB) {
                        BW_LOG_ERROR(
                            "Capture video: ffmpeg pipe write failed (%s, written=%llu); aborting both streams",
                            EncoderModeName(activeMode),
                            static_cast<unsigned long long>(writtenPairs)
                        );
                        procA.AbortAndClose();
                        procB.AbortAndClose();
                        videoRecording_.store(false, std::memory_order_release);
                        videoQueue_.Close();
                        videoQueue_.ClearRemaining();
                        aborted = true;
                        break;
                    }

                    ++writtenPairs;
                }

                if (!aborted) {
                    DWORD exitA = 0u;
                    DWORD exitB = 0u;
                    FinalizeDualFfmpegProcesses(procA, procB, 15000u, exitA, exitB);
                    finalizedCleanly = (exitA == 0u && exitB == 0u);

                    const PairedFrameQueueStats qStats = videoQueue_.GetStats();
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
                }
            }
        }
    } catch (const std::exception& e) {
        BW_LOG_ERROR("Capture video worker: exception: %s", e.what());
        videoRecording_.store(false, std::memory_order_release);
        videoQueue_.Close();
        videoQueue_.ClearRemaining();
    } catch (...) {
        BW_LOG_ERROR("Capture video worker: unknown exception");
        videoRecording_.store(false, std::memory_order_release);
        videoQueue_.Close();
        videoQueue_.ClearRemaining();
    }

    {
        std::lock_guard<std::mutex> lock(videoMutex_);
        if (finalizedCleanly && writtenPairs > 0u) {
            lastVideoVanillaPath_ = params.vanillaPath;
            lastVideoBwPath_ = params.bwPath;
        }
        videoSessionActive_ = false;
    }
    {
        std::lock_guard<std::mutex> statLock(queueMutex_);
        stats_.videoPairsWritten += writtenPairs;
        stats_.videoEncoderFallbacks += fallbackCount;
    }
}

} // namespace bw::dx7
