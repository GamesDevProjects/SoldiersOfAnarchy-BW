#include "dx7/dx7_bridge.h"
#include "dx7/dx7_config.h"
#include "dx7/dx7_ddraw.h"

#include <windows.h>

#include <atomic>
#include <cstdint>

namespace {

HMODULE g_ddrawModule = nullptr;
INIT_ONCE g_initOnce = INIT_ONCE_STATIC_INIT;
std::atomic<bool> g_dx7Initialized{false};

BOOL CALLBACK InitDx7Once(PINIT_ONCE, PVOID, PVOID*) {
    bw::dx7::InitDx7Runtime(g_ddrawModule);
    g_dx7Initialized.store(true, std::memory_order_release);
    return TRUE;
}

void EnsureDx7Initialized() {
    if (g_dx7Initialized.load(std::memory_order_acquire)) {
        return;
    }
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

// Keep ABI version probe pure (must not trigger runtime/log initialization).
extern "C" uint32_t WINAPI bw_dx7_get_abi_version(void) {
    return bw::dx7_bridge::kBwDx7BridgeAbiVersion;
}

extern "C" void WINAPI bw_dx7_set_scene_mode(uint32_t mode) {
    EnsureDx7Initialized();
    bw::dx7::SetBridgeSceneMode(mode);
}

extern "C" void WINAPI bw_dx7_set_pass_tag(uint32_t tag) {
    EnsureDx7Initialized();
    bw::dx7::SetBridgePassTag(tag);
}

extern "C" uint32_t WINAPI bw_dx7_is_csm_active(void) {
    EnsureDx7Initialized();
    return bw::dx7::IsBridgeCsmActive() ? 1u : 0u;
}

extern "C" uint32_t WINAPI bw_dx7_should_skip_stock_shadow_rtt(void) {
    EnsureDx7Initialized();
    return bw::dx7::ShouldSkipStockShadowRtt() ? 1u : 0u;
}

extern "C" void WINAPI bw_dx7_mark_world_geometry_end(void) {
    EnsureDx7Initialized();
    bw::dx7::MarkBridgeWorldGeometryEnd();
}

extern "C" void WINAPI bw_dx7_mark_world_end(void) {
    EnsureDx7Initialized();
    bw::dx7::MarkBridgeWorldEnd();
}

extern "C" void WINAPI bw_dx7_submit_light(const BwDx7DynamicLight* light) {
    EnsureDx7Initialized();
    bw::dx7::SubmitBridgeLight(light);
}

extern "C" void WINAPI bw_dx7_submit_loot_markers(const BwDx7LootMarker* markers, uint32_t count) {
    EnsureDx7Initialized();
    bw::dx7::SubmitBridgeLootMarkers(markers, count);
}

extern "C" void WINAPI bw_dx7_set_pause_banner(const BwDx7PauseBannerState* state) {
    EnsureDx7Initialized();
    bw::dx7::SetBridgePauseBanner(state);
}

extern "C" void WINAPI bw_dx7_submit_pause_overlay(
    const BwDx7PauseSegment* segments,
    uint32_t segmentCount,
    const BwDx7PauseMarker* markers,
    uint32_t markerCount
) {
    EnsureDx7Initialized();
    bw::dx7::SubmitBridgePauseOverlay(segments, segmentCount, markers, markerCount);
}

extern "C" void WINAPI bw_dx7_set_sim_time(float simTimeSec) {
    EnsureDx7Initialized();
    bw::dx7::SetBridgeSimTime(simTimeSec);
}

extern "C" void WINAPI bw_dx7_submit_grass_benders(const BwDx7GrassBender* benders, uint32_t count) {
    EnsureDx7Initialized();
    bw::dx7::SubmitBridgeGrassBenders(benders, count);
}

extern "C" void WINAPI bw_dx7_set_model_tag(uint32_t modelTagHash) {
    EnsureDx7Initialized();
    bw::dx7::SetBridgeModelTag(modelTagHash);
}

extern "C" void WINAPI bw_dx7_tag_texture_surface(void* ddsSurface7, const char* vfsPath) {
    EnsureDx7Initialized();
    bw::dx7::TagBridgeTextureSurface(ddsSurface7, vfsPath);
}

extern "C" void WINAPI bw_dx7_set_map_bounds(float worldWidth, float worldHeight) {
    EnsureDx7Initialized();
    bw::dx7::SetBridgeMapBounds(worldWidth, worldHeight);
}

extern "C" void WINAPI bw_dx7_submit_blast_stamps(const BwDx7BlastStamp* stamps, uint32_t count) {
    EnsureDx7Initialized();
    bw::dx7::SubmitBridgeBlastStamps(stamps, count);
}

extern "C" void WINAPI bw_dx7_clear_blast_mask(void) {
    EnsureDx7Initialized();
    bw::dx7::ClearBridgeBlastMask();
}

extern "C" uint32_t WINAPI bw_dx7_save_blast_mask(const wchar_t* sidecarPath) {
    EnsureDx7Initialized();
    return bw::dx7::SaveBridgeBlastMask(sidecarPath) ? 1u : 0u;
}

extern "C" uint32_t WINAPI bw_dx7_load_blast_mask(const wchar_t* sidecarPath) {
    EnsureDx7Initialized();
    return bw::dx7::LoadBridgeBlastMask(sidecarPath) ? 1u : 0u;
}

extern "C" void WINAPI bw_dx7_clear_asset_caches(void) {
    EnsureDx7Initialized();
    bw::dx7::RequestBridgeAssetCacheClear();
}

extern "C" int WINAPI bw_dx7_submit_skinned_char(const BwSkinnedCharDrawDesc* desc) {
    EnsureDx7Initialized();
    return bw::dx7::SubmitBridgeSkinnedChar(desc) ? 1 : 0;
}

extern "C" int WINAPI bw_dx7_eval_char_socket(
    uint64_t entityKey,
    uint32_t rigId,
    uint32_t animStemHash,
    float floatFrame,
    uint32_t socketId,
    float outMatrix16[16]
) {
    EnsureDx7Initialized();
    return bw::dx7::EvalBridgeCharSocket(
        entityKey,
        rigId,
        animStemHash,
        floatFrame,
        socketId,
        outMatrix16
    ) ? 1 : 0;
}

extern "C" void WINAPI bw_dx7_set_char_vanilla_tag(uint32_t enabled) {
    EnsureDx7Initialized();
    bw::dx7::SetBridgeCharVanillaTag(enabled);
}

extern "C" uint32_t WINAPI bw_dx7_is_dual_pass_recording(void) {
    EnsureDx7Initialized();
    return bw::dx7::IsBridgeDualPassRecording() ? 1u : 0u;
}

extern "C" uint32_t WINAPI bw_dx7_submit_vfx_event(const BwDx7VfxEvent* evt) {
    EnsureDx7Initialized();
    return bw::dx7::SubmitBridgeVfxEvent(evt) ? 1u : 0u;
}

extern "C" uint32_t WINAPI bw_dx7_submit_vfx_emitter(const BwDx7VfxEmitter* emitter) {
    EnsureDx7Initialized();
    return bw::dx7::SubmitBridgeVfxEmitter(emitter) ? 1u : 0u;
}

extern "C" void WINAPI bw_dx7_set_vfx_vanilla_tag(uint32_t enabled) {
    EnsureDx7Initialized();
    bw::dx7::SetBridgeVfxVanillaTag(enabled);
}

extern "C" uint32_t WINAPI bw_dx7_is_vfx_active(void) {
    EnsureDx7Initialized();
    return bw::dx7::IsBridgeVfxActive() ? 1u : 0u;
}

extern "C" uint32_t WINAPI bw_dx7_submit_weather(const BwDx7WeatherState* state) {
    EnsureDx7Initialized();
    return bw::dx7::SubmitBridgeWeather(state) ? 1u : 0u;
}

extern "C" uint32_t WINAPI bw_dx7_push_achievement_toast(const BwDx7AchievementToast* toast) {
    EnsureDx7Initialized();
    return bw::dx7::PushBridgeAchievementToast(toast) ? 1u : 0u;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        g_ddrawModule = hinstDLL;
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        if (!lpvReserved) {
            bw::dx7::ResetBridgeState();
            bw::dx7::ShutdownDx7Runtime();
        }
    }
    return TRUE;
}
