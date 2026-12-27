#include "dx7/dx7_config.h"
#include "dx7/dx7_ddraw.h"

#include <windows.h>

namespace {

HMODULE g_ddrawModule = nullptr;
INIT_ONCE g_initOnce = INIT_ONCE_STATIC_INIT;

BOOL CALLBACK InitDx7Once(PINIT_ONCE, PVOID, PVOID*) {
    bw::dx7::InitDx7Runtime(g_ddrawModule);
    return TRUE;
}

void EnsureDx7Initialized() {
    InitOnceExecuteOnce(&g_initOnce, InitDx7Once, nullptr, nullptr);
}

} // namespace

extern "C" HRESULT WINAPI DirectDrawCreate(
    GUID* lpGUID,
    bw::dx7::IDirectDraw** lplpDD,
    IUnknown* pUnkOuter
) {
    EnsureDx7Initialized();
    return bw::dx7::CreateDirectDraw(lpGUID, lplpDD, pUnkOuter);
}

extern "C" HRESULT WINAPI DirectDrawCreateEx(
    GUID* lpGUID,
    LPVOID* lplpDD,
    REFIID iid,
    IUnknown* pUnkOuter
) {
    EnsureDx7Initialized();
    return bw::dx7::CreateDirectDrawEx(lpGUID, lplpDD, iid, pUnkOuter);
}

extern "C" HRESULT WINAPI DirectDrawEnumerateExA(
    bw::dx7::LPDDENUMCALLBACKEXA lpCallback,
    LPVOID lpContext,
    DWORD dwFlags
) {
    EnsureDx7Initialized();
    return bw::dx7::EnumerateDirectDrawExA(lpCallback, lpContext, dwFlags);
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        g_ddrawModule = hinstDLL;
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        if (!lpvReserved) {
            bw::dx7::ShutdownDx7Runtime();
        }
    }
    return TRUE;
}
