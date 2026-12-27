#include "common/bw_aob.h"
#include "common/bw_config.h"
#include "common/bw_signatures.h"
#include "hook/bw_build_info.h"
#include "hook/patch_live_log.h"
#include "hook/patch_window_focus.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void Expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define EXPECT(expr) Expect((expr), #expr, __LINE__)

std::string ReadTextFile(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::filesystem::path MakeUniqueTempDir(const wchar_t* tag) {
    const auto base = std::filesystem::temp_directory_path();
    const std::wstring name =
        std::wstring(L"soa_bw_test_") + tag + L"_" + std::to_wstring(GetCurrentProcessId());
    const auto dir = base / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

void TestAoBScanner() {
    const auto pat = bw::ParseAoBPattern("55 8B EC ?? 68 ? ? ? ?");
    EXPECT(pat.has_value());
    EXPECT(pat->bytes.size() == 9);
    EXPECT(pat->mask[3] == 0);
    EXPECT(pat->mask[4] == 1 && pat->bytes[4] == 0x68);

    const std::vector<uint8_t> buf = {
        0x90, 0x90,
        0x55, 0x8B, 0xEC, 0xAA, 0x68, 0x11, 0x22, 0x33, 0x44,
        0xC3
    };
    const auto hit = bw::ScanUnique(buf.data(), buf.size(), "55 8B EC ?? 68 ?? ?? ?? ??");
    EXPECT(hit.has_value());
    EXPECT(*hit == reinterpret_cast<uintptr_t>(buf.data() + 2));

    // Duplicate match must fail ScanUnique.
    const std::vector<uint8_t> dup = {0x55, 0x8B, 0xEC, 0x55, 0x8B, 0xEC};
    EXPECT(!bw::ScanUnique(dup.data(), dup.size(), "55 8B EC").has_value());
    EXPECT(!bw::ParseAoBPattern("ZZ 00").has_value());

    // Offline PE section helpers must reject missing files and invalid patterns gracefully.
    EXPECT(!bw::LoadPeFileSection(L"nonexistent_bw_pe_file.exe", ".text").has_value());
    bw::PeFileSection synthetic{};
    synthetic.imageBase = 0x00400000u;
    synthetic.virtualAddress = 0x00001000u;
    synthetic.bytes = buf;
    const auto count = bw::CountPeFileSectionMatches(synthetic, "55 8B EC ?? 68 ?? ?? ?? ??");
    EXPECT(count.has_value() && *count == 1);
    const auto va = bw::ScanPeFileSectionUnique(synthetic, "55 8B EC ?? 68 ?? ?? ?? ??");
    EXPECT(va.has_value() && *va == 0x00401002u);
    EXPECT(!bw::CountPeFileSectionMatches(synthetic, "ZZ").has_value());
    EXPECT(!bw::ScanPeFileSectionUnique(synthetic, "90").has_value()); // 2 matches -> nullopt
}

void TestConfigParser() {
    // Defaults
    const bw::Config defaults = bw::ParseConfigText("");
    EXPECT(defaults.enabled == true);
    EXPECT(defaults.liveLog == true);
    EXPECT(defaults.displayMode == bw::DisplayMode::Borderless);
    EXPECT(defaults.borderlessWindow == true);
    EXPECT(defaults.keepFocus == true);
    EXPECT(defaults.logVerbose == false);
    EXPECT(std::string(bw::DisplayModeName(bw::DisplayMode::Borderless)) == "borderless");
    EXPECT(std::string(bw::DisplayModeName(bw::DisplayMode::Windowed)) == "windowed");
    EXPECT(std::string(bw::DisplayModeName(bw::DisplayMode::Fullscreen)) == "fullscreen");

    const char* sample =
        "; comment\n"
        "[General]\n"
        "Enabled = true\n"
        "LiveLog = 0\n"
        "LogVerbose = 1\n"
        "[Display]\n"
        "BorderlessWindow = off\n"
        "KeepFocus = yes\n"
        "WidescreenHud = 0\n"
        "[QoL]\n"
        "SkipIntro = false\n"
        "ActivePause = on\n"
        "FixMissingSounds = 1\n";

    const bw::Config cfg = bw::ParseConfigText(sample);
    EXPECT(cfg.enabled == true);
    EXPECT(cfg.liveLog == false);
    EXPECT(cfg.logVerbose == true);
    EXPECT(cfg.displayMode == bw::DisplayMode::Fullscreen);
    EXPECT(cfg.borderlessWindow == false);
    EXPECT(cfg.keepFocus == true);
    EXPECT(cfg.widescreenHud == false);
    EXPECT(cfg.skipIntro == false);
    EXPECT(cfg.activePause == true);
    EXPECT(cfg.fixMissingSounds == true);

    // Explicit DisplayMode values (case-insensitive, trimmed).
    const bw::Config windowed = bw::ParseConfigText("[Display]\nDisplayMode = WINDOWED \n");
    EXPECT(windowed.displayMode == bw::DisplayMode::Windowed);
    EXPECT(windowed.borderlessWindow == false);

    const bw::Config fullscreen = bw::ParseConfigText("[Display]\nDisplayMode = Fullscreen\nKeepFocus = 0\n");
    EXPECT(fullscreen.displayMode == bw::DisplayMode::Fullscreen);
    EXPECT(fullscreen.borderlessWindow == false);
    EXPECT(fullscreen.keepFocus == false);

    const bw::Config borderless = bw::ParseConfigText("[Display]\nDisplayMode = borderless\n");
    EXPECT(borderless.displayMode == bw::DisplayMode::Borderless);
    EXPECT(borderless.borderlessWindow == true);

    // Explicit DisplayMode takes precedence over legacy BorderlessWindow in either order.
    const bw::Config modeWins1 = bw::ParseConfigText(
        "[Display]\nBorderlessWindow = 1\nDisplayMode = windowed\n");
    EXPECT(modeWins1.displayMode == bw::DisplayMode::Windowed);
    EXPECT(modeWins1.borderlessWindow == false);

    const bw::Config modeWins2 = bw::ParseConfigText(
        "[Display]\nDisplayMode = borderless\nBorderlessWindow = 0\n");
    EXPECT(modeWins2.displayMode == bw::DisplayMode::Borderless);
    EXPECT(modeWins2.borderlessWindow == true);

    // Legacy BorderlessWindow fallback when DisplayMode is omitted or invalid.
    const bw::Config legacyOn = bw::ParseConfigText("[Display]\nBorderlessWindow = 1\n");
    EXPECT(legacyOn.displayMode == bw::DisplayMode::Borderless);
    EXPECT(legacyOn.borderlessWindow == true);

    const bw::Config invalidMode = bw::ParseConfigText("[Display]\nDisplayMode = invalid_mode\n");
    EXPECT(invalidMode.displayMode == bw::DisplayMode::Borderless);
    EXPECT(invalidMode.borderlessWindow == true);

    const bw::Config liveEnabled = bw::ParseConfigText("[General]\nLiveLog = 1\n");
    EXPECT(liveEnabled.liveLog == true);

    const bw::Config liveDisabled = bw::ParseConfigText("[General]\nLiveLog = false\n");
    EXPECT(liveDisabled.liveLog == false);

    // Verify LoadConfig writes DisplayMode=borderless and LiveLog=1 in default INI.
    const auto dir = MakeUniqueTempDir(L"cfg");
    const auto iniPath = dir / L"soa_bw.ini";
    const bw::Config loaded = bw::LoadConfig(iniPath.wstring());
    EXPECT(loaded.liveLog == true);
    EXPECT(loaded.displayMode == bw::DisplayMode::Borderless);
    EXPECT(loaded.keepFocus == true);
    const std::string written = ReadTextFile(iniPath);
    EXPECT(written.find("LiveLog=1") != std::string::npos);
    EXPECT(written.find("DisplayMode=borderless") != std::string::npos);
    EXPECT(written.find("KeepFocus=1") != std::string::npos);
    EXPECT(written.find("\xE2\x80\x94") == std::string::npos); // zero em dashes

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void TestWindowFocusLogic() {
    const bw::WindowRect workArea{0, 40, 1920, 1080}; // 1920x1040 work area (e.g. top taskbar)

    // 1. Borderless mode: WS_POPUP | WS_VISIBLE, strip WS_EX_TOPMOST, (0, 0), desktop size.
    {
        bw::WindowCreateParams in{};
        in.exStyle = WS_EX_APPWINDOW | WS_EX_TOPMOST;
        in.style = WS_OVERLAPPEDWINDOW;
        in.x = 100;
        in.y = 50;
        in.width = 800;
        in.height = 600;

        const bw::WindowCreateParams out = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Borderless, in, 2560, 1440, workArea, 1920, 1080, false);
        EXPECT(out.style == static_cast<uint32_t>(WS_POPUP | WS_VISIBLE));
        EXPECT((out.exStyle & WS_EX_TOPMOST) == 0);
        EXPECT((out.exStyle & WS_EX_APPWINDOW) != 0);
        EXPECT(out.x == 0);
        EXPECT(out.y == 0);
        EXPECT(out.width == 2560);
        EXPECT(out.height == 1440);

        // Fallback to registry resolution if desktop metrics are unavailable.
        const bw::WindowCreateParams regFallback = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Borderless, in, 0, 0, workArea, 1600, 900, false);
        EXPECT(regFallback.width == 1600);
        EXPECT(regFallback.height == 900);

        // Fallback to passed dimensions if both desktop and registry are unavailable.
        const bw::WindowCreateParams passFallback = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Borderless, in, 0, 0, workArea, 0, 0, false);
        EXPECT(passFallback.width == 800);
        EXPECT(passFallback.height == 600);
    }

    // 2. Windowed mode: WS_OVERLAPPEDWINDOW, AdjustWindowRectEx exact client size, centered in work area.
    {
        bw::WindowCreateParams in{};
        in.exStyle = WS_EX_APPWINDOW | WS_EX_TOPMOST;
        in.style = WS_OVERLAPPEDWINDOW;
        in.x = 0;
        in.y = 0;
        in.width = 800;
        in.height = 600;

        const bw::WindowCreateParams out = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Windowed, in, 1920, 1080, workArea, 1280, 720, false);
        EXPECT((out.style & WS_OVERLAPPEDWINDOW) == WS_OVERLAPPEDWINDOW);
        EXPECT((out.style & WS_POPUP) == 0);
        EXPECT((out.exStyle & WS_EX_TOPMOST) == 0);

        RECT expectedRc{0, 0, 1280, 720};
        EXPECT(AdjustWindowRectEx(&expectedRc, out.style, FALSE, out.exStyle) != FALSE);
        const int32_t expectedW = static_cast<int32_t>(expectedRc.right - expectedRc.left);
        const int32_t expectedH = static_cast<int32_t>(expectedRc.bottom - expectedRc.top);
        EXPECT(expectedW > 1280);
        EXPECT(expectedH > 720);
        EXPECT(out.width == expectedW);
        EXPECT(out.height == expectedH);
        EXPECT(out.x == workArea.left + ((workArea.right - workArea.left) - expectedW) / 2);
        EXPECT(out.y == workArea.top + ((workArea.bottom - workArea.top) - expectedH) / 2);

        // When registry resolution is absent, falls back to passed width/height (still adjusted).
        const bw::WindowCreateParams fallbackOut = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Windowed, in, 1920, 1080, workArea, 0, 0, false);
        RECT expectedFallback{0, 0, 800, 600};
        EXPECT(AdjustWindowRectEx(&expectedFallback, fallbackOut.style, FALSE, fallbackOut.exStyle) != FALSE);
        EXPECT(fallbackOut.width == expectedFallback.right - expectedFallback.left);
        EXPECT(fallbackOut.height == expectedFallback.bottom - expectedFallback.top);

        // Oversized client area must clamp top-left to workArea so the title bar stays reachable.
        const bw::WindowCreateParams oversized = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Windowed, in, 1920, 1080, workArea, 1920, 1080, false);
        EXPECT(oversized.x == workArea.left);
        EXPECT(oversized.y == workArea.top);
    }

    // 3. Fullscreen mode: parameters pass through completely untouched.
    {
        bw::WindowCreateParams in{};
        in.exStyle = WS_EX_APPWINDOW | WS_EX_TOPMOST;
        in.style = WS_POPUP;
        in.x = 12;
        in.y = 34;
        in.width = 800;
        in.height = 600;

        const bw::WindowCreateParams out = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Fullscreen, in, 1920, 1080, workArea, 1280, 720, false);
        EXPECT(out.exStyle == in.exStyle);
        EXPECT(out.style == in.style);
        EXPECT(out.x == in.x);
        EXPECT(out.y == in.y);
        EXPECT(out.width == in.width);
        EXPECT(out.height == in.height);
    }

    // 4. CreateWindowExA scoping predicate (zero collateral on child windows or -o dialog).
    constexpr uintptr_t kCreateRet = 0x00628257u;
    const void* const fakeParent = reinterpret_cast<const void*>(0x1234);
    EXPECT(bw::ShouldInterceptMainWindowCreate(true, kCreateRet, kCreateRet, WS_OVERLAPPEDWINDOW, nullptr));
    EXPECT(bw::ShouldInterceptMainWindowCreate(true, kCreateRet, kCreateRet, WS_POPUP, nullptr));
    EXPECT(!bw::ShouldInterceptMainWindowCreate(false, kCreateRet, kCreateRet, WS_OVERLAPPEDWINDOW, nullptr));
    EXPECT(!bw::ShouldInterceptMainWindowCreate(true, kCreateRet + 4, kCreateRet, WS_OVERLAPPEDWINDOW, nullptr));
    EXPECT(!bw::ShouldInterceptMainWindowCreate(true, kCreateRet, 0, WS_OVERLAPPEDWINDOW, nullptr));
    EXPECT(!bw::ShouldInterceptMainWindowCreate(true, kCreateRet, kCreateRet, WS_CHILD | WS_VISIBLE, nullptr));
    EXPECT(!bw::ShouldInterceptMainWindowCreate(true, kCreateRet, kCreateRet, WS_OVERLAPPEDWINDOW, fakeParent));

    // 5. ShowWindow focus-loss SW_MINIMIZE suppression predicate (both paths).
    const void* const mainHwnd = reinterpret_cast<const void*>(0x00110022);
    const void* const dialogHwnd = reinterpret_cast<const void*>(0x00330044);
    constexpr uintptr_t kMin1Ret = 0x0062853Fu;
    constexpr uintptr_t kMin2Ret = 0x0062865Au;
    EXPECT(bw::ShouldSuppressShowWindow(true, mainHwnd, mainHwnd, SW_MINIMIZE, kMin1Ret, kMin1Ret, kMin2Ret));
    EXPECT(bw::ShouldSuppressShowWindow(true, mainHwnd, mainHwnd, SW_MINIMIZE, kMin2Ret, kMin1Ret, kMin2Ret));
    EXPECT(!bw::ShouldSuppressShowWindow(false, mainHwnd, mainHwnd, SW_MINIMIZE, kMin1Ret, kMin1Ret, kMin2Ret));
    EXPECT(!bw::ShouldSuppressShowWindow(true, mainHwnd, dialogHwnd, SW_MINIMIZE, kMin1Ret, kMin1Ret, kMin2Ret));
    EXPECT(!bw::ShouldSuppressShowWindow(true, nullptr, mainHwnd, SW_MINIMIZE, kMin1Ret, kMin1Ret, kMin2Ret));
    EXPECT(!bw::ShouldSuppressShowWindow(true, mainHwnd, mainHwnd, SW_SHOWNORMAL, kMin1Ret, kMin1Ret, kMin2Ret));
    EXPECT(!bw::ShouldSuppressShowWindow(true, mainHwnd, mainHwnd, SW_MINIMIZE, 0x00629999u, kMin1Ret, kMin2Ret));

    // 6. SetWindowLongA WS_SYSMENU suppression predicate (borderless only).
    constexpr uintptr_t kStyleRet = 0x00628641u;
    const auto styleWithSysMenu = static_cast<int32_t>(WS_POPUP | WS_VISIBLE | WS_SYSMENU);
    const auto styleNoSysMenu = static_cast<int32_t>(WS_POPUP | WS_VISIBLE);
    EXPECT(bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu, kStyleRet, kStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        false, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu, kStyleRet, kStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Windowed, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu, kStyleRet, kStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Fullscreen, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu, kStyleRet, kStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, dialogHwnd, GWL_STYLE, styleWithSysMenu, kStyleRet, kStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_EXSTYLE, styleWithSysMenu, kStyleRet, kStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleNoSysMenu, kStyleRet, kStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu, kStyleRet + 2, kStyleRet));

    // 7. Stock fullscreen with KeepFocus=0 installs nothing.
    bw::Config stockCfg{};
    stockCfg.displayMode = bw::DisplayMode::Fullscreen;
    stockCfg.keepFocus = false;
    EXPECT(!bw::InstallWindowFocusPatch(stockCfg));
}

void TestBuildClassifier() {
    EXPECT(bw::ClassifyBuild(0x0035CEBCu, false) == bw::GameBuild::Retail_112178_RU);
    EXPECT(bw::ClassifyBuild(0x0035CEFCu, true) == bw::GameBuild::Retail_112178_EN);
    EXPECT(bw::ClassifyBuild(0x0035CEBCu, true) == bw::GameBuild::Unknown);
    EXPECT(bw::ClassifyBuild(0x00123456u, false) == bw::GameBuild::Unknown);
}

void TestLiveLogHelpersAndHook() {
    // Basename matching
    EXPECT(bw::IsTraceLogPath("tracefile.log"));
    EXPECT(bw::IsTraceLogPath("TRACEFILE.LOG"));
    EXPECT(bw::IsTraceLogPath("TraceFile.Log"));
    EXPECT(bw::IsTraceLogPath("C:\\Games\\SoA\\tracefile.log"));
    EXPECT(bw::IsTraceLogPath("C:/Games/SoA/TRACEFILE.LOG"));
    EXPECT(bw::IsTraceLogPath(".\\tracefile.log"));
    EXPECT(!bw::IsTraceLogPath(""));
    EXPECT(!bw::IsTraceLogPath("tracefile.prev.log"));
    EXPECT(!bw::IsTraceLogPath("my_tracefile.log"));
    EXPECT(!bw::IsTraceLogPath("tracefile.log.bak"));
    EXPECT(!bw::IsTraceLogPath("C:\\Games\\SoA\\tracefile.log\\"));

    // Sibling prev-log path construction
    EXPECT(bw::BuildPrevLogPath("tracefile.log") == "tracefile.prev.log");
    EXPECT(bw::BuildPrevLogPath("TRACEFILE.LOG") == "tracefile.prev.log");
    EXPECT(bw::BuildPrevLogPath("C:\\Games\\SoA\\tracefile.log") == "C:\\Games\\SoA\\tracefile.prev.log");
    EXPECT(bw::BuildPrevLogPath("C:/Games/SoA/TraceFile.Log") == "C:/Games/SoA/tracefile.prev.log");
    EXPECT(bw::BuildPrevLogPath(".\\tracefile.log") == ".\\tracefile.prev.log");

    // CreateFileA filter predicate
    EXPECT(bw::ShouldInterceptTraceLogCreate("tracefile.log", GENERIC_WRITE, 0, CREATE_ALWAYS));
    EXPECT(bw::ShouldInterceptTraceLogCreate(
        "C:\\Games\\SoA\\TraceFile.Log", GENERIC_READ | GENERIC_WRITE, 0, CREATE_ALWAYS));
    EXPECT(!bw::ShouldInterceptTraceLogCreate("tracefile.log", GENERIC_WRITE, FILE_SHARE_READ, CREATE_ALWAYS));
    EXPECT(!bw::ShouldInterceptTraceLogCreate("tracefile.log", GENERIC_WRITE, 0, OPEN_EXISTING));
    EXPECT(!bw::ShouldInterceptTraceLogCreate("tracefile.log", GENERIC_WRITE, 0, OPEN_ALWAYS));
    EXPECT(!bw::ShouldInterceptTraceLogCreate("tracefile.log", GENERIC_READ, 0, CREATE_ALWAYS));
    EXPECT(!bw::ShouldInterceptTraceLogCreate("other.log", GENERIC_WRITE, 0, CREATE_ALWAYS));
    EXPECT(!bw::ShouldInterceptTraceLogCreate(nullptr, GENERIC_WRITE, 0, CREATE_ALWAYS));

    // Config toggle: LiveLog=0 must not install hook.
    bw::Config disabledCfg{};
    disabledCfg.liveLog = false;
    EXPECT(!bw::InstallLiveLogPatch(disabledCfg));

    // End-to-end IAT hook check on this test executable's KERNEL32!CreateFileA slot.
    const auto dir = MakeUniqueTempDir(L"livelog");
    const std::string logPath = (dir / "tracefile.log").string();
    const std::string prevPath = (dir / "tracefile.prev.log").string();

    {
        std::ofstream ofs(logPath, std::ios::binary);
        ofs << "previous-run-log\n";
    }

    bw::Config enabledCfg{};
    enabledCfg.liveLog = true;
    const bool installed = bw::InstallLiveLogPatch(enabledCfg);
    EXPECT(installed);

    if (installed) {
        HANDLE hLog = CreateFileA(
            logPath.c_str(),
            GENERIC_WRITE,
            0, // stock game passes dwShareMode = 0
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
        EXPECT(hLog != INVALID_HANDLE_VALUE);

        if (hLog != INVALID_HANDLE_VALUE) {
            const char msg[] = "live-run-log\n";
            DWORD written = 0;
            EXPECT(WriteFile(hLog, msg, static_cast<DWORD>(sizeof(msg) - 1), &written, nullptr) != FALSE);

            // External reader must be able to read live while hLog is still open.
            HANDLE hReader = CreateFileA(
                logPath.c_str(),
                GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr
            );
            EXPECT(hReader != INVALID_HANDLE_VALUE);
            if (hReader != INVALID_HANDLE_VALUE) {
                char buf[64]{};
                DWORD bytesRead = 0;
                EXPECT(ReadFile(hReader, buf, sizeof(buf) - 1, &bytesRead, nullptr) != FALSE);
                EXPECT(std::string(buf, bytesRead) == "live-run-log\n");
                CloseHandle(hReader);
            }

            CloseHandle(hLog);
        }

        // Previous log must have been rotated to sibling tracefile.prev.log.
        EXPECT(std::filesystem::exists(prevPath));
        EXPECT(ReadTextFile(prevPath) == "previous-run-log\n");

        // Second creation in the same process must NOT re-rotate tracefile.prev.log.
        HANDLE hSecond = CreateFileA(
            logPath.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
        EXPECT(hSecond != INVALID_HANDLE_VALUE);
        if (hSecond != INVALID_HANDLE_VALUE) {
            CloseHandle(hSecond);
        }
        EXPECT(ReadTextFile(prevPath) == "previous-run-log\n");

        bw::UninstallLiveLogPatch();
    }

    // Verify fresh run without pre-existing tracefile.log does not fail on missing prev copy.
    std::error_code ec;
    std::filesystem::remove(logPath, ec);
    std::filesystem::remove(prevPath, ec);
    if (bw::InstallLiveLogPatch(enabledCfg)) {
        HANDLE hFresh = CreateFileA(
            logPath.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
        EXPECT(hFresh != INVALID_HANDLE_VALUE);
        if (hFresh != INVALID_HANDLE_VALUE) {
            CloseHandle(hFresh);
        }
        EXPECT(!std::filesystem::exists(prevPath));
        bw::UninstallLiveLogPatch();
    }

    std::filesystem::remove_all(dir, ec);
}

void VerifyRetailBinarySignatures(const wchar_t* envName, const char* buildLabel, bool expectSimonSchusterLogo) {
    const wchar_t* envVal = _wgetenv(envName);
    if (!envVal || envVal[0] == L'\0') {
        std::printf("[SKIP] %ls is not set; skipping offline PE32 AoB verification for %s.\n", envName, buildLabel);
        return;
    }

    const std::filesystem::path exePath(envVal);
    std::printf("[CHECK] Verifying %zu registered AoB signatures against %s...\n",
                bw::sig::kAllSignatures.size(), buildLabel);

    // Verify all primary PE32 sections load cleanly.
    const auto textSec = bw::LoadPeFileSection(exePath, ".text");
    const auto rdataSec = bw::LoadPeFileSection(exePath, ".rdata");
    const auto dataSec = bw::LoadPeFileSection(exePath, ".data");
    EXPECT(textSec.has_value() && !textSec->bytes.empty());
    EXPECT(rdataSec.has_value() && !rdataSec->bytes.empty());
    EXPECT(dataSec.has_value() && !dataSec->bytes.empty());
    if (!textSec || !rdataSec || !dataSec) {
        return;
    }

    std::map<std::string, const bw::PeFileSection*> secCache;
    secCache[".text"] = &(*textSec);
    secCache[".rdata"] = &(*rdataSec);
    secCache[".data"] = &(*dataSec);

    for (const auto& sig : bw::sig::kAllSignatures) {
        const auto it = secCache.find(sig.section);
        bw::PeFileSection dynamicSec{};
        const bw::PeFileSection* targetSec = nullptr;
        if (it != secCache.end()) {
            targetSec = it->second;
        } else {
            auto loaded = bw::LoadPeFileSection(exePath, sig.section);
            if (loaded) {
                dynamicSec = std::move(*loaded);
                targetSec = &dynamicSec;
            }
        }

        if (!targetSec) {
            std::fprintf(stderr, "FAIL: [%s] could not load section %s for %s\n",
                         buildLabel, sig.section, sig.name);
            ++g_failures;
            continue;
        }

        const auto count = bw::CountPeFileSectionMatches(*targetSec, sig.pattern);
        const auto va = bw::ScanPeFileSectionUnique(*targetSec, sig.pattern);
        if (!count || *count != 1 || !va) {
            std::fprintf(stderr, "FAIL: [%s] signature %s in %s expected 1 match, got %s\n",
                         buildLabel, sig.name, sig.section,
                         count ? std::to_string(*count).c_str() : "invalid");
            ++g_failures;
        }
    }

    // Exercise path-based overloads directly.
    const auto pathCount = bw::CountPeFileSectionMatches(
        exePath, bw::sig::kTraceFileCreateCall.section, bw::sig::kTraceFileCreateCall.pattern);
    EXPECT(pathCount.has_value() && *pathCount == 1);
    const auto pathVa = bw::ScanPeFileSectionUnique(
        exePath, bw::sig::kTraceFileCreateCall.section, bw::sig::kTraceFileCreateCall.pattern);
    EXPECT(pathVa.has_value());

    // Verify window/focus call-site return offsets point immediately past a 6-byte FF 15 IAT call.
    auto verifyIatCallSite = [&](const bw::sig::SignatureSpec& sigSpec, uintptr_t callOff, uintptr_t retOff) {
        const auto siteVa = bw::ScanPeFileSectionUnique(*textSec, sigSpec.pattern);
        EXPECT(siteVa.has_value());
        EXPECT(retOff == callOff + 6);
        if (!siteVa) return;
        const uint64_t secBaseVa =
            static_cast<uint64_t>(textSec->imageBase) + static_cast<uint64_t>(textSec->virtualAddress);
        EXPECT(*siteVa >= secBaseVa);
        const size_t callIdx = static_cast<size_t>((*siteVa - secBaseVa) + callOff);
        EXPECT(callIdx + 6 <= textSec->bytes.size());
        if (callIdx + 6 <= textSec->bytes.size()) {
            EXPECT(textSec->bytes[callIdx] == 0xFF && textSec->bytes[callIdx + 1] == 0x15);
        }
    };

    EXPECT(bw::ScanPeFileSectionUnique(*textSec, bw::sig::kWindowSetup.pattern).has_value());
    verifyIatCallSite(
        bw::sig::kCreateWindowSite,
        bw::sig::kCreateWindowCallOffset,
        bw::sig::kCreateWindowReturnOffset
    );
    verifyIatCallSite(
        bw::sig::kMessageHandlerMinimize1,
        bw::sig::kMessageHandlerMinimize1CallOffset,
        bw::sig::kMessageHandlerMinimize1ReturnOffset
    );
    verifyIatCallSite(
        bw::sig::kMinimize2,
        bw::sig::kMinimize2CallOffset,
        bw::sig::kMinimize2ReturnOffset
    );
    verifyIatCallSite(
        bw::sig::kWmActivateAppStyle,
        bw::sig::kWmActivateAppStyleCallOffset,
        bw::sig::kWmActivateAppStyleReturnOffset
    );

    // Sanity-check .data section scanning on real retail builds.
    // "tracefile.log\0"
    const auto traceLogStrCount = bw::CountPeFileSectionMatches(
        *dataSec, "74 72 61 63 65 66 69 6C 65 2E 6C 6F 67 00");
    EXPECT(traceLogStrCount.has_value() && *traceLogStrCount == 1);

    // "s_s_logo.bik\0" exists only in EN v1.1.2.178, not RU Russobit-M v1.1.2.178.
    const auto logoStrCount = bw::CountPeFileSectionMatches(
        *dataSec, "73 5F 73 5F 6C 6F 67 6F 2E 62 69 6B 00");
    EXPECT(logoStrCount.has_value() && *logoStrCount == (expectSimonSchusterLogo ? 1u : 0u));
}

void TestOfflinePeAoBVerification() {
    VerifyRetailBinarySignatures(L"BW_SOA_RU_EXE", "RU v1.1.2.178", false);
    VerifyRetailBinarySignatures(L"BW_SOA_EN_EXE", "EN v1.1.2.178", true);
}

} // namespace

int main() {
    TestAoBScanner();
    TestConfigParser();
    TestWindowFocusLogic();
    TestBuildClassifier();
    TestLiveLogHelpersAndHook();
    TestOfflinePeAoBVerification();

    if (g_failures > 0) {
        std::fprintf(stderr, "%d test(s) failed.\n", g_failures);
        return 1;
    }
    std::printf("All bw_common tests passed.\n");
    return 0;
}
