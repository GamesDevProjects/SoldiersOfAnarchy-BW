#pragma once

#ifdef BW_ENABLE_CAPTURE_AB

#include "common/bw_config.h"

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace bw {

// Retail PickR1 hit entry layout (16 bytes, identical in RU & EN v1.1.2.178).
struct PickEntry {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    void* hitObj = nullptr;
};
static_assert(sizeof(PickEntry) == 16u, "PickEntry must match retail 16-byte layout");

// Retail MSVC6 std::vector<PickEntry> layout passed to CLandscape::PickR1 (16 bytes).
struct PickVec {
    uint8_t pad[4]{};
    PickEntry* begin = nullptr;
    PickEntry* end = nullptr;
    PickEntry* cap = nullptr;
};
static_assert(sizeof(PickVec) == 16u, "PickVec must match retail 16-byte layout");

struct CaptureVehicleEntry {
    uint32_t templateId = 0u;
    const char* name = "";
};

// 19 cyclic campaign vehicles (Units.olb 0..22 strictly excluding aircraft 2, 10, 22 and motorcycle 7).
inline constexpr size_t kCaptureVehicleCount = 19u;
inline constexpr std::array<CaptureVehicleEntry, kCaptureVehicleCount> kCaptureVehicles{{
    { 0u, "Hummer"},
    { 1u, "Ural"},
    { 3u, "2S3"},
    { 4u, "BTR-80"},
    { 5u, "BM-21"},
    { 6u, "BMP-1"},
    { 8u, "Mi-24 Hind"},
    { 9u, "Mi-8 Hip"},
    {11u, "MD-500"},
    {12u, "OH-58"},
    {13u, "T-80"},
    {14u, "T-55"},
    {15u, "Shilka"},
    {16u, "M1A1"},
    {17u, "Vulcan"},
    {18u, "Wolf"},
    {19u, "GAZ-69"},
    {20u, "GAZ-69A"},
    {21u, "Rager"},
}};

// Pure cyclic vehicle index tracker (advances strictly on successful spawn; resets to 0 on mission change).
class CaptureVehicleCycle {
public:
    size_t CurrentIndex() const noexcept { return index_; }
    const CaptureVehicleEntry& Current() const noexcept { return kCaptureVehicles[index_]; }

    void RecordSpawnResult(bool spawnSucceeded) noexcept {
        if (spawnSucceeded) {
            index_ = (index_ + 1u) % kCaptureVehicleCount;
        }
    }

    void Reset() noexcept { index_ = 0u; }

private:
    size_t index_ = 0u;
};

// Pure predicate: returns true when HandleMessage should suppress the message (return 0).
// When captureEnabled is true, suppresses all WM_KEYDOWN/WM_KEYUP/WM_SYSKEYDOWN/WM_SYSKEYUP
// for VK_F1..VK_F12 (layout-independent) EXCEPT Alt+F4.
bool ShouldSuppressCaptureFKey(
    bool captureEnabled,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam
) noexcept;

// Pure predicate: returns true on a non-autorepeat keydown matching spawnVehicleKey
// (never triggers on Alt+F4 or when captureEnabled is false).
bool ShouldTriggerCaptureSpawnKey(
    bool captureEnabled,
    int spawnVehicleKey,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam
) noexcept;

// Pure helper: scales client-area cursor coordinates into active DesignSpace coordinates.
// Returns false if client dimensions are invalid or cursor lies outside [0, clientW) x [0, clientH).
bool ClientCursorToDesignSpace(
    int32_t clientX,
    int32_t clientY,
    int32_t clientW,
    int32_t clientH,
    float designW,
    float designH,
    float& outDesignX,
    float& outDesignY
) noexcept;

// Pure helper: extracts the first finite ground hit (hitObj == nullptr) from PickR1 results.
bool ExtractGroundPickPoint(
    const PickEntry* begin,
    const PickEntry* end,
    float& outX,
    float& outY
) noexcept;

// Installs Capture-mode HandleMessage F1..F12 suppression hook and resolves vehicle spawner bindings.
// MUST be called strictly AFTER InstallWindowFocusPatch and InstallWidescreenCorePatch.
bool InstallCaptureDevPatch(const Config& cfg);

// Removes Capture-mode HandleMessage hook, unregisters mission lifecycle listener, and resets state.
// MUST be called strictly BEFORE UninstallWidescreenCorePatch and UninstallWindowFocusPatch.
void UninstallCaptureDevPatch();

// Executes any pending F8 vehicle spawn synchronously on the main CY2KMission::Tick thread.
void TickCaptureDev(void* mission);

} // namespace bw

#endif // BW_ENABLE_CAPTURE_AB
