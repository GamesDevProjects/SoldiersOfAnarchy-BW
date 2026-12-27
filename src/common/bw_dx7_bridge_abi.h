#pragma once

#include <windows.h>

#include <cstdint>

namespace bw::dx7_bridge {

// Semantic scene modes pushed from version.dll (patch_render_pass) to ddraw.dll.
enum class SceneMode : uint32_t {
    Unknown = 0u,
    Start   = 1u,
    Bunker  = 2u,
    Mission = 3u,
};

// Semantic render pass tags pushed from version.dll to ddraw.dll.
enum class PassTag : uint32_t {
    Default          = 0u,
    LandscapeTerrain = 1u,
};

// Undecorated WINAPI export names exposed by ddraw.dll.
inline constexpr const char* kExportSetSceneMode = "bw_dx7_set_scene_mode";
inline constexpr const char* kExportSetPassTag = "bw_dx7_set_pass_tag";
inline constexpr const char* kExportIsCsmActive = "bw_dx7_is_csm_active";
inline constexpr const char* kExportShouldSkipStockShadowRtt = "bw_dx7_should_skip_stock_shadow_rtt";

// Win32 x86 __stdcall (WINAPI) function pointer typedefs for dynamic GetProcAddress resolution.
using SetSceneModeFn = void(WINAPI*)(uint32_t mode);
using SetPassTagFn = void(WINAPI*)(uint32_t tag);
using IsCsmActiveFn = uint32_t(WINAPI*)(void);
using ShouldSkipStockShadowRttFn = uint32_t(WINAPI*)(void);

// Sanitizes raw uint32_t ABI values against valid enum ranges (unknown values map to default).
constexpr SceneMode SanitizeSceneMode(uint32_t raw) noexcept {
    switch (raw) {
        case static_cast<uint32_t>(SceneMode::Start):   return SceneMode::Start;
        case static_cast<uint32_t>(SceneMode::Bunker):  return SceneMode::Bunker;
        case static_cast<uint32_t>(SceneMode::Mission): return SceneMode::Mission;
        default:                                        return SceneMode::Unknown;
    }
}

constexpr PassTag SanitizePassTag(uint32_t raw) noexcept {
    switch (raw) {
        case static_cast<uint32_t>(PassTag::LandscapeTerrain): return PassTag::LandscapeTerrain;
        default:                                               return PassTag::Default;
    }
}

} // namespace bw::dx7_bridge
