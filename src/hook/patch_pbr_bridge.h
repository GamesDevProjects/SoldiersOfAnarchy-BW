#pragma once

#include "common/bw_config.h"

#include <cstdint>
#include <string>

namespace bw {

// Normalizes a retail .diff3D path (e.g. "Objects\\Units\\Ural\\ural_h.diff3d") into a
// lowercase model stem with live LOD suffixes (_h/_m/_l) stripped ("ural"), preserving
// wreck suffixes ("ural_ex").
std::string NormalizeDiff3dModelStem(const char* path);

// Returns deterministic 32-bit FNV-1a hash of the normalized model stem (0 if empty).
uint32_t ComputeDiff3dModelTagHash(const char* path);

// Installs Stage 6 texture VFS tagging (CDXApp::LoadTexture) and 3D mesh model tagging
// (objectsMgr::LoadObject + Mesh::ctor/Clone/dtor/Render) forwarding to ddraw.dll ABI v4.
bool InstallPbrBridgePatch(const Config& cfg);
void UninstallPbrBridgePatch();

// Returns true while the shared Mesh::Render hook (0x0062CE20) is active.
bool IsPbrBridgeInstalled() noexcept;

} // namespace bw
