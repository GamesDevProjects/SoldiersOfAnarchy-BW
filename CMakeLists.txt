cmake_minimum_required(VERSION 3.20)
cmake_policy(SET CMP0091 NEW)

# When configured inside a Visual Studio Developer Prompt on a machine that also has
# 64-bit LLVM/Clang on PATH, select the active MSVC cl.exe unless overridden.
if(DEFINED ENV{VCToolsInstallDir} AND NOT CMAKE_C_COMPILER AND NOT CMAKE_CXX_COMPILER
   AND "$ENV{CC}" STREQUAL "" AND "$ENV{CXX}" STREQUAL "")
    find_program(_BW_MSVC_CL NAMES cl.exe cl NO_DEFAULT_PATH PATHS ENV PATH)
    if(_BW_MSVC_CL)
        set(CMAKE_C_COMPILER "${_BW_MSVC_CL}" CACHE FILEPATH "C compiler")
        set(CMAKE_CXX_COMPILER "${_BW_MSVC_CL}" CACHE FILEPATH "C++ compiler")
    endif()
endif()

project(SoldiersOfAnarchyBW VERSION 1.0.0 LANGUAGES C CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR
        "SoldiersOfAnarchy-BW must be built as 32-bit Win32 x86 (target game is Win32 x86). "
        "Detected CMAKE_SIZEOF_VOID_P=${CMAKE_SIZEOF_VOID_P}.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BW_ENABLE_CAPTURE_AB "Enable Dual-Pass Before/After showcase capture tool (disable for public releases)" OFF)

# Self-contained Win32 x86 binaries with no external VC++ redistributable dependency.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
foreach(cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${cfg} "${CMAKE_BINARY_DIR}")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${cfg} "${CMAKE_BINARY_DIR}")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_${cfg} "${CMAKE_BINARY_DIR}/lib")
endforeach()

# ---------------------------------------------------------------------------
# Third-party vendored libraries (offline build, zero network access)
# ---------------------------------------------------------------------------

add_library(minhook STATIC
    third_party/minhook/src/buffer.c
    third_party/minhook/src/hook.c
    third_party/minhook/src/trampoline.c
    third_party/minhook/src/hde/hde32.c
)
target_include_directories(minhook PUBLIC
    third_party/minhook/include
)
if(MSVC)
    target_compile_options(minhook PRIVATE /W0)
endif()

# ---------------------------------------------------------------------------
# Shared compiler settings
# ---------------------------------------------------------------------------

function(bw_configure_target target_name)
    target_compile_definitions(${target_name} PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _CRT_SECURE_NO_WARNINGS
    )
    if(MSVC)
        target_compile_options(${target_name} PRIVATE
            /W4
            /permissive-
            /utf-8
        )
    endif()
endfunction()

# ---------------------------------------------------------------------------
# bw_common: file logger, INI config, PE AoB scanner, memory patch helpers
# ---------------------------------------------------------------------------

add_library(bw_common STATIC
    src/common/bw_logger.h
    src/common/bw_logger.cpp
    src/common/bw_config.h
    src/common/bw_config.cpp
    src/common/bw_aob.h
    src/common/bw_aob.cpp
    src/common/bw_memory.h
    src/common/bw_memory.cpp
    src/common/bw_signatures.h
    src/common/bw_dx7_bridge_abi.h
    src/common/bw_char_pose.h
    src/common/bw_char_pose.cpp
)
target_include_directories(bw_common PUBLIC src)
target_link_libraries(bw_common PUBLIC minhook)
if(BW_ENABLE_CAPTURE_AB)
    target_compile_definitions(bw_common PUBLIC BW_ENABLE_CAPTURE_AB=1)
endif()
bw_configure_target(bw_common)

# ---------------------------------------------------------------------------
# bw_hook_core: build detection & clean-room runtime patch modules
# ---------------------------------------------------------------------------

add_library(bw_hook_core STATIC
    src/common/bw_achievements.h
    src/common/bw_achievements.cpp
    src/hook/bw_build_info.h
    src/hook/bw_build_info.cpp
    src/hook/bw_game_state.h
    src/hook/bw_game_state.cpp
    src/hook/bw_input_guard.h
    src/hook/bw_input_guard.cpp
    src/hook/bw_runtime.h
    src/hook/bw_runtime.cpp
    src/hook/patch_live_log.h
    src/hook/patch_live_log.cpp
    src/hook/patch_window_focus.h
    src/hook/patch_window_focus.cpp
    src/hook/patch_ddraw_frame.h
    src/hook/patch_ddraw_frame.cpp
    src/hook/patch_skip_intro.h
    src/hook/patch_skip_intro.cpp
    src/hook/patch_missing_sounds.h
    src/hook/patch_missing_sounds.cpp
    src/hook/patch_sound_volume.h
    src/hook/patch_sound_volume.cpp
    src/hook/patch_mission5b_voice.h
    src/hook/patch_mission5b_voice.cpp
    src/hook/patch_modern_controls.h
    src/hook/patch_modern_controls.cpp
    src/hook/patch_camera.h
    src/hook/patch_camera.cpp
    src/hook/patch_active_pause.h
    src/hook/patch_active_pause.cpp
    src/hook/patch_render_pass.h
    src/hook/patch_render_pass.cpp
    src/hook/patch_dynamic_lights.h
    src/hook/patch_dynamic_lights.cpp
    src/hook/patch_vfx_bridge.h
    src/hook/patch_vfx_bridge.cpp
    src/hook/patch_loot_highlight.h
    src/hook/patch_loot_highlight.cpp
    src/hook/patch_grass_bridge.h
    src/hook/patch_grass_bridge.cpp
    src/hook/patch_blast_cutout.h
    src/hook/patch_blast_cutout.cpp
    src/hook/patch_achievements.h
    src/hook/patch_achievements.cpp
    src/hook/patch_pbr_bridge.h
    src/hook/patch_pbr_bridge.cpp
    src/hook/patch_skinned_char.h
    src/hook/patch_skinned_char.cpp
    src/hook/patch_lod.h
    src/hook/patch_lod.cpp
    src/hook/bw_design_space.h
    src/hook/bw_design_space.cpp
    src/hook/patch_widescreen_core.h
    src/hook/patch_widescreen_core.cpp
    src/hook/patch_widescreen_ui.h
    src/hook/patch_widescreen_ui.cpp
    src/hook/patch_widescreen_layout.h
    src/hook/patch_widescreen_layout.cpp
    src/hook/bw_smart_astar.h
    src/hook/bw_smart_astar.cpp
    src/hook/bw_movescript_coop.h
    src/hook/bw_movescript_coop.cpp
    src/hook/patch_pathfinding_router.h
    src/hook/patch_pathfinding_router.cpp
    src/hook/patch_pathfinding_movescript.h
    src/hook/patch_pathfinding_movescript.cpp
)
target_include_directories(bw_hook_core PUBLIC src)
target_link_libraries(bw_hook_core PUBLIC bw_common user32 advapi32 shell32 ole32)
if(BW_ENABLE_CAPTURE_AB)
    target_sources(bw_hook_core PRIVATE
        src/hook/patch_capture_dev.h
        src/hook/patch_capture_dev.cpp
    )
endif()
bw_configure_target(bw_hook_core)

# ---------------------------------------------------------------------------
# version.dll: lightweight Win32 proxy DLL loaded automatically by soa.exe
# ---------------------------------------------------------------------------

add_library(soa_bw_version SHARED
    src/proxy/version_proxy.cpp
    src/proxy/version_proxy.def
)
set_target_properties(soa_bw_version PROPERTIES
    OUTPUT_NAME "version"
    PREFIX ""
)
target_link_libraries(soa_bw_version PRIVATE bw_hook_core)
bw_configure_target(soa_bw_version)

# ---------------------------------------------------------------------------
# bw_dx7_core: clean-room DirectDraw 7 / Direct3D 7 -> D3D11 renderer core
# (kept strictly decoupled from bw_hook_core)
# ---------------------------------------------------------------------------

add_library(bw_dx7_core STATIC
    src/dx7/dx7_abi.h
    src/dx7/dx7_guids.h
    src/dx7/dx7_config.h
    src/dx7/dx7_config.cpp
    src/dx7/dx7_assets.h
    src/dx7/dx7_assets.cpp
    src/dx7/dx7_bridge.h
    src/dx7/dx7_bridge.cpp
    src/dx7/dx7_formats.h
    src/dx7/dx7_formats.cpp
    src/dx7/dx7_state.h
    src/dx7/dx7_state.cpp
    src/dx7/dx7_csm.h
    src/dx7/dx7_csm.cpp
    src/dx7/dx7_blast_mask.h
    src/dx7/dx7_blast_mask.cpp
    src/dx7/dx7_shaders.h
    src/dx7/dx7_grass.h
    src/dx7/dx7_grass.cpp
    src/dx7/dx7_pbr.h
    src/dx7/dx7_pbr.cpp
    src/dx7/dx7_glb.h
    src/dx7/dx7_glb.cpp
    src/dx7/dx7_mesh_override.h
    src/dx7/dx7_mesh_override.cpp
    src/dx7/dx7_instanced_mesh.h
    src/dx7/dx7_instanced_mesh.cpp
    src/dx7/dx7_char_manifest.h
    src/dx7/dx7_char_manifest.cpp
    src/dx7/dx7_skinned_char.h
    src/dx7/dx7_skinned_char.cpp
    src/dx7/dx7_vfx.h
    src/dx7/dx7_vfx.cpp
    src/dx7/dx7_d3d11.h
    src/dx7/dx7_d3d11.cpp
    src/dx7/dx7_surface.h
    src/dx7/dx7_surface.cpp
    src/dx7/dx7_d3d.h
    src/dx7/dx7_d3d.cpp
    src/dx7/dx7_device.h
    src/dx7/dx7_device.cpp
    src/dx7/dx7_vb.h
    src/dx7/dx7_vb.cpp
    src/dx7/dx7_ddraw.h
    src/dx7/dx7_ddraw.cpp
)
target_include_directories(bw_dx7_core
    PUBLIC src
    PRIVATE third_party/stb
)
target_link_libraries(bw_dx7_core PUBLIC bw_common d3d11 dxgi d3dcompiler user32 gdi32 winmm)
if(BW_ENABLE_CAPTURE_AB)
    target_sources(bw_dx7_core PRIVATE
        src/dx7/dx7_capture.h
        src/dx7/dx7_capture.cpp
    )
    target_link_libraries(bw_dx7_core PUBLIC windowscodecs ole32)
endif()
bw_configure_target(bw_dx7_core)

# ---------------------------------------------------------------------------
# ddraw.dll: clean-room DirectDraw 7 / Direct3D 7 -> D3D11 proxy DLL
# ---------------------------------------------------------------------------

add_library(soa_bw_ddraw SHARED
    src/proxy/ddraw_proxy.cpp
    src/proxy/ddraw_proxy.def
)
set_target_properties(soa_bw_ddraw PROPERTIES
    OUTPUT_NAME "ddraw"
    PREFIX ""
)
target_link_libraries(soa_bw_ddraw PRIVATE bw_dx7_core)
bw_configure_target(soa_bw_ddraw)

# ---------------------------------------------------------------------------
# Unit tests (CTest)
# ---------------------------------------------------------------------------

enable_testing()

add_executable(bw_tests
    tests/test_common.cpp
)
target_link_libraries(bw_tests PRIVATE bw_hook_core)
add_dependencies(bw_tests soa_bw_ddraw)
bw_configure_target(bw_tests)

add_test(NAME bw_common_tests COMMAND bw_tests)

add_executable(bw_dx7_tests
    tests/dx7_tests.cpp
)
target_link_libraries(bw_dx7_tests PRIVATE bw_dx7_core)
add_dependencies(bw_dx7_tests soa_bw_ddraw)
bw_configure_target(bw_dx7_tests)

add_test(NAME bw_dx7_tests COMMAND bw_dx7_tests)
