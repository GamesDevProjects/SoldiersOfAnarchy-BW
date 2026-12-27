#pragma once

#include "common/bw_dx7_bridge_abi.h"

#include <cstdint>

namespace bw::dx7 {

// Lock-free atomic scene mode and pass tag state shared between ddraw.dll C ABI exports
// and the D3D7/D3D11 renderer (Dx7Direct3DDevice / D3D11Backend).
void SetBridgeSceneMode(uint32_t mode) noexcept;
dx7_bridge::SceneMode GetBridgeSceneMode() noexcept;

void SetBridgePassTag(uint32_t tag) noexcept;
dx7_bridge::PassTag GetBridgePassTag() noexcept;

void SetBridgeCsmReady(bool ready) noexcept;
bool IsBridgeCsmReady() noexcept;

// Returns true when sceneMode == Mission, csmReady == true, and active shadow config
// has shadows.enabled == true (matching REQ-8 / REQ-10).
bool IsBridgeCsmActive();

// Returns true ONLY when sceneMode == Mission, csmReady == true, and active shadow config
// has both shadows.enabled and shadows.skipStockShadowRtt enabled.
bool ShouldSkipStockShadowRtt();

// Resets scene mode, pass tag, csmReady, and any test config override back to initial defaults.
void ResetBridgeState() noexcept;

// Test-only lightweight shadow-config override so unit tests can exercise all 4 gating
// conditions of ShouldSkipStockShadowRtt() without mutating global DX7 config files.
void SetBridgeShadowConfigOverrideForTest(bool shadowsEnabled, bool skipStockShadowRtt) noexcept;
void ClearBridgeShadowConfigOverrideForTest() noexcept;

} // namespace bw::dx7
