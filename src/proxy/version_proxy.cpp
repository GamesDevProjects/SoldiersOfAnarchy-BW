#include "common/bw_memory.h"
#include "hook/bw_build_info.h"
#include "hook/bw_runtime.h"

#include <windows.h>

#include <cstdint>

namespace {

constexpr size_t kVersionExportCount = 17;

const char* const kVersionExportNames[kVersionExportCount] = {
    "GetFileVersionInfoA",
    "GetFileVersionInfoByHandle",
    "GetFileVersionInfoExA",
    "GetFileVersionInfoExW",
    "GetFileVersionInfoSizeA",
    "GetFileVersionInfoSizeExA",
    "GetFileVersionInfoSizeExW",
    "GetFileVersionInfoSizeW",
    "GetFileVersionInfoW",
    "VerFindFileA",
    "VerFindFileW",
    "VerInstallFileA",
    "VerInstallFileW",
    "VerLanguageNameA",
    "VerLanguageNameW",
    "VerQueryValueA",
    "VerQueryValueW",
};

HMODULE g_realVersion = nullptr;
FARPROC g_realFuncs[kVersionExportCount]{};
INIT_ONCE g_loadOnce = INIT_ONCE_STATIC_INIT;

using GetStartupInfoAFn = VOID(WINAPI*)(LPSTARTUPINFOA);
GetStartupInfoAFn g_origGetStartupInfoA = nullptr;

BOOL CALLBACK LoadRealVersionOnce(PINIT_ONCE, PVOID, PVOID*) {
    wchar_t sysDir[MAX_PATH]{};
    const UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 16) {
        return FALSE;
    }

    wchar_t fullPath[MAX_PATH]{};
    lstrcpynW(fullPath, sysDir, MAX_PATH);
    lstrcatW(fullPath, L"\\version.dll");

    g_realVersion = LoadLibraryW(fullPath);
    if (!g_realVersion) {
        return FALSE;
    }

    for (size_t i = 0; i < kVersionExportCount; ++i) {
        g_realFuncs[i] = GetProcAddress(g_realVersion, kVersionExportNames[i]);
    }
    return TRUE;
}

extern "C" void __stdcall EnsureRealVersionLoaded() {
    InitOnceExecuteOnce(&g_loadOnce, LoadRealVersionOnce, nullptr, nullptr);
}

VOID WINAPI HookedGetStartupInfoA(LPSTARTUPINFOA lpStartupInfo) {
    // Restore original IAT pointer immediately so subsequent calls have zero overhead.
    if (g_origGetStartupInfoA) {
        bw::PatchIatSlot(
            GetModuleHandleW(nullptr),
            "KERNEL32.dll",
            "GetStartupInfoA",
            reinterpret_cast<void*>(g_origGetStartupInfoA),
            nullptr
        );
    }

    bw::Runtime::Initialize();

    if (g_origGetStartupInfoA) {
        g_origGetStartupInfoA(lpStartupInfo);
    } else {
        GetStartupInfoA(lpStartupInfo);
    }
}

} // namespace

#define DEFINE_VERSION_PROXY(idx, name, argBytes)                           \
    extern "C" __declspec(naked) void __cdecl Proxy_##name() {              \
        __asm { cmp dword ptr [g_realFuncs + (idx) * 4], 0 }                \
        __asm { jne short resolved }                                        \
        __asm { pushfd }                                                    \
        __asm { pushad }                                                    \
        __asm { call EnsureRealVersionLoaded }                              \
        __asm { popad }                                                     \
        __asm { popfd }                                                     \
        __asm { cmp dword ptr [g_realFuncs + (idx) * 4], 0 }                \
        __asm { je short missing }                                          \
        __asm { resolved: jmp dword ptr [g_realFuncs + (idx) * 4] }         \
        __asm { missing: xor eax, eax }                                     \
        __asm { ret argBytes }                                              \
    }

DEFINE_VERSION_PROXY(0,  GetFileVersionInfoA,        16)
DEFINE_VERSION_PROXY(1,  GetFileVersionInfoByHandle, 16)
DEFINE_VERSION_PROXY(2,  GetFileVersionInfoExA,      20)
DEFINE_VERSION_PROXY(3,  GetFileVersionInfoExW,      20)
DEFINE_VERSION_PROXY(4,  GetFileVersionInfoSizeA,     8)
DEFINE_VERSION_PROXY(5,  GetFileVersionInfoSizeExA,  12)
DEFINE_VERSION_PROXY(6,  GetFileVersionInfoSizeExW,  12)
DEFINE_VERSION_PROXY(7,  GetFileVersionInfoSizeW,     8)
DEFINE_VERSION_PROXY(8,  GetFileVersionInfoW,        16)
DEFINE_VERSION_PROXY(9,  VerFindFileA,               32)
DEFINE_VERSION_PROXY(10, VerFindFileW,               32)
DEFINE_VERSION_PROXY(11, VerInstallFileA,            32)
DEFINE_VERSION_PROXY(12, VerInstallFileW,            32)
DEFINE_VERSION_PROXY(13, VerLanguageNameA,           12)
DEFINE_VERSION_PROXY(14, VerLanguageNameW,           12)
DEFINE_VERSION_PROXY(15, VerQueryValueA,             16)
DEFINE_VERSION_PROXY(16, VerQueryValueW,             16)

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID /*lpvReserved*/) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        // Only patch the host EXE IAT when loaded into a recognized SoA v1.1.2.178 build.
        if (bw::DetectCurrentBuild().build != bw::GameBuild::Unknown) {
            // Loader-lock-safe bootstrap: swap a single IAT slot in the host EXE so
            // bw::Runtime::Initialize() executes synchronously on the main thread right
            // after Windows releases the loader lock and before WinMain() runs.
            void* orig = nullptr;
            if (bw::PatchIatSlot(
                    GetModuleHandleW(nullptr),
                    "KERNEL32.dll",
                    "GetStartupInfoA",
                    reinterpret_cast<void*>(&HookedGetStartupInfoA),
                    &orig)) {
                g_origGetStartupInfoA = reinterpret_cast<GetStartupInfoAFn>(orig);
                // Pin version.dll for the lifetime of the process so MinHook trampolines
                // are never unmapped or torn down under the OS loader lock.
                HMODULE pinnedSelf = nullptr;
                GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                    reinterpret_cast<LPCWSTR>(&DllMain),
                    &pinnedSelf
                );
            }
        }
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        // Never invoke bw::Runtime::Shutdown() (MinHook teardown) or FreeLibrary()
        // under the OS loader lock. On recognized SoA hosts version.dll is pinned
        // until process termination reclaims all resources safely.
    }
    return TRUE;
}
