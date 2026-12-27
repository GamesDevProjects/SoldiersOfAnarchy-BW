#pragma once

#include "common/bw_config.h"
#include "hook/bw_design_space.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace bw {

// Verified runtime Layout container vector offsets (identical in RU & EN v1.1.2.178).
inline constexpr size_t kLayoutRecordsBeginOffset = 0x08u;
inline constexpr size_t kLayoutRecordsEndOffset = 0x0Cu;

// Defensive bounds for runtime LayoutRecord vector validation.
inline constexpr size_t kMaxLayoutRecordCount = 4096u;
inline constexpr size_t kMaxLayoutNameLength = 256u;

// Exact count of LAY_MISSION_* records in LAY_MISSION_MAIN.lay (version 2).
inline constexpr size_t kMissionLayoutRuleCount = 42u;

// Verified 48-byte (0x30) runtime layout record stored in memory by LayoutLoad.
// CRITICAL: Runtime coordinate order is (left, right, top, bottom) at +0x04/+0x08/+0x0C/+0x10,
// NOT the on-disk (left, top, right, bottom) order.
struct LayoutRecord {
    void* vtable = nullptr;     // +0x00
    float left = 0.0f;          // +0x04
    float right = 0.0f;         // +0x08 (RIGHT before TOP)
    float top = 0.0f;           // +0x0C
    float bottom = 0.0f;        // +0x10
    uint32_t stringData = 0;    // +0x14
    const char* name = nullptr; // +0x18
    uint32_t nameLength = 0;    // +0x1C
    uint32_t stringAux = 0;     // +0x20
    uint32_t id = 0;            // +0x24
    uint32_t resource = 0;      // +0x28
    uint32_t auxiliary = 0;     // +0x2C
};

static_assert(sizeof(LayoutRecord) == 0x30u, "LayoutRecord size must be 0x30 bytes");
static_assert(offsetof(LayoutRecord, vtable) == 0x00u, "LayoutRecord::vtable offset mismatch");
static_assert(offsetof(LayoutRecord, left) == 0x04u, "LayoutRecord::left offset mismatch");
static_assert(offsetof(LayoutRecord, right) == 0x08u, "LayoutRecord::right offset mismatch");
static_assert(offsetof(LayoutRecord, top) == 0x0Cu, "LayoutRecord::top offset mismatch");
static_assert(offsetof(LayoutRecord, bottom) == 0x10u, "LayoutRecord::bottom offset mismatch");
static_assert(offsetof(LayoutRecord, stringData) == 0x14u, "LayoutRecord::stringData offset mismatch");
static_assert(offsetof(LayoutRecord, name) == 0x18u, "LayoutRecord::name offset mismatch");
static_assert(offsetof(LayoutRecord, nameLength) == 0x1Cu, "LayoutRecord::nameLength offset mismatch");
static_assert(offsetof(LayoutRecord, stringAux) == 0x20u, "LayoutRecord::stringAux offset mismatch");
static_assert(offsetof(LayoutRecord, id) == 0x24u, "LayoutRecord::id offset mismatch");
static_assert(offsetof(LayoutRecord, resource) == 0x28u, "LayoutRecord::resource offset mismatch");
static_assert(offsetof(LayoutRecord, auxiliary) == 0x2Cu, "LayoutRecord::auxiliary offset mismatch");

enum class MissionLayoutRule : uint8_t {
    TopLeft,            // (0, 0)
    TopRight,           // (dx, 0)
    TopCenter,          // (dx/2, 0)
    BottomLeft,         // (0, dy)
    BottomCenter,       // (dx/2, dy)
    BottomRight,        // (dx, dy)
    RightCenter,        // (dx, dy/2)
    Center,             // (dx/2, dy/2)
    Untouched,          // Dynamic popups (KONTEXTMENUE, ATTACKCONTEXT)
    StretchTopBar,      // MOVIECUT1: right += dx
    StretchBottomBar,   // MOVIECUT2, CHATSENDEN: right += dx, top += dy, bottom += dy
    StretchRightColumn, // MULTIPLAYER_STATISTIK: left += dx, right += dx, bottom += dy
};

struct MissionLayoutRuleEntry {
    std::string_view name;
    MissionLayoutRule rule;
};

struct MissionLayoutLoadTargets {
    uintptr_t layoutLoadAddr = 0; // Decoded E8 rel32 target (LayoutLoad)
    uintptr_t returnAddr = 0;     // MISSION_LAYOUT_LOAD_CALL + 0x0C
};

// Self-contained Win32 x86 Direct3D 7 viewport binary layout (matches D3DVIEWPORT7).
struct D3DViewport7 {
    uint32_t dwX = 0;
    uint32_t dwY = 0;
    uint32_t dwWidth = 0;
    uint32_t dwHeight = 0;
    float dvMinZ = 0.0f;
    float dvMaxZ = 1.0f;
};

static_assert(sizeof(D3DViewport7) == 0x18u, "D3DViewport7 size must be 0x18 bytes");
static_assert(offsetof(D3DViewport7, dwX) == 0x00u, "D3DViewport7::dwX offset mismatch");
static_assert(offsetof(D3DViewport7, dwY) == 0x04u, "D3DViewport7::dwY offset mismatch");
static_assert(offsetof(D3DViewport7, dwWidth) == 0x08u, "D3DViewport7::dwWidth offset mismatch");
static_assert(offsetof(D3DViewport7, dwHeight) == 0x0Cu, "D3DViewport7::dwHeight offset mismatch");
static_assert(offsetof(D3DViewport7, dvMinZ) == 0x10u, "D3DViewport7::dvMinZ offset mismatch");
static_assert(offsetof(D3DViewport7, dvMaxZ) == 0x14u, "D3DViewport7::dvMaxZ offset mismatch");

// Verified Win32 x86 IDirect3DDevice7 COM vtable slots (IUnknown + IDirect3DDevice7).
inline constexpr size_t kD3DDevice7VtableSlotSetViewport = 13u; // +0x34
inline constexpr size_t kD3DDevice7VtableSlotGetViewport = 15u; // +0x3C

struct StartSkyBindings {
    uintptr_t startSkyRenderAddr = 0;  // Decoded E8 rel32 target CStartSky::Render
    uintptr_t d3dDeviceGlobalAddr = 0; // Decoded global IDirect3DDevice7** address in .data
};

using StartSkyRenderFn = long(__thiscall*)(void* sky);

// Decodes CStartSky::Render from CY2KStart::Render + 0x07 (E8 rel32) and statically
// extracts and cross-validates the global IDirect3DDevice7** pointer from CStartSky::Render
// instructions (RU + EN v1.1.2.178). Does not inspect startRenderVa + 0x00..0x06 so it stays
// valid even after patch_render_pass installs a MinHook prologue detour at CY2KStart::Render.
std::optional<StartSkyBindings> ResolveStartSkyBindings(
    const uint8_t* textBytes,
    size_t textSize,
    uintptr_t textBaseVa,
    uintptr_t startRenderVa
);

// Computes the exact centered 4:3 Start menu pixel rectangle inside savedVp using the active
// DesignSpace (matching rootX = (ds.w - 800) * 0.5, rootY = (ds.h - 600) * 0.5, 800x600).
// Preserves dvMinZ/dvMaxZ and clamps strictly to savedVp bounds.
// Returns std::nullopt when no shrink is needed (4:3, invalid dims, or equal to savedVp).
std::optional<D3DViewport7> ComputeStartMenuViewportRect(
    const D3DViewport7& savedVp,
    const DesignSpace& ds
);

// RAII viewport guard for CStartSky::Render: queries GetViewport (+0x3C), sets the centered
// 4:3 Start menu viewport via SetViewport (+0x34) when strictly smaller, and unconditionally
// restores the saved viewport on scope exit.
class ScopedStartSkyViewportClip {
public:
    ScopedStartSkyViewportClip(void* d3dDevice7, const DesignSpace& ds) noexcept;
    ~ScopedStartSkyViewportClip();

    ScopedStartSkyViewportClip(const ScopedStartSkyViewportClip&) = delete;
    ScopedStartSkyViewportClip& operator=(const ScopedStartSkyViewportClip&) = delete;

    bool Applied() const noexcept { return applied_; }

private:
    using D3DDevice7ViewportFn = long(__stdcall*)(void* device, D3DViewport7* viewport);

    void* device_ = nullptr;
    D3DDevice7ViewportFn setVp_ = nullptr;
    D3DViewport7 savedVp_{};
    bool applied_ = false;
};

// Executes CStartSky::Render wrapped in ScopedStartSkyViewportClip (fail-safe when d3dDevice7 is null).
long ExecuteStartSkyRenderWithViewportClip(
    void* sky,
    StartSkyRenderFn orig,
    void* d3dDevice7,
    const DesignSpace& ds
);

struct MissionLayoutReflowStats {
    bool validSpan = false;
    size_t totalRecords = 0;
    size_t matchedRecords = 0;
    size_t modifiedRecords = 0;
    size_t unknownRecords = 0;
};

// Returns all 42 exact ASCII LAY_MISSION_* reflow rule entries.
std::span<const MissionLayoutRuleEntry> GetMissionLayoutRules();

// Looks up the reflow rule strictly by exact ASCII element name (never numeric ID).
std::optional<MissionLayoutRule> LookupMissionLayoutRule(std::string_view name);

// Decodes the E8 rel32 LayoutLoad call target at MISSION_LAYOUT_LOAD_CALL + 0x07
// and computes the expected return address at MISSION_LAYOUT_LOAD_CALL + 0x0C.
std::optional<MissionLayoutLoadTargets> ResolveMissionLayoutLoadTargets(
    const uint8_t* siteBytes,
    size_t availableBytes,
    uintptr_t siteVa
);

// Pure hook-scoping predicate: reflows ONLY when SUCCEEDED(hr), layout != nullptr,
// and returnAddress matches MISSION_LAYOUT_LOAD_CALL + 0x0C.
bool ShouldReflowLayoutLoad(
    long hr,
    uintptr_t returnAddress,
    uintptr_t expectedMissionLayoutReturnAddress,
    const void* layout
);

// Validates runtime [begin, end) LayoutRecord pointer bounds and 0x30-byte alignment.
bool ValidateLayoutRecordSpan(
    const LayoutRecord* begin,
    const LayoutRecord* end,
    size_t& countOut
);

// Applies the widescreen reflow rule for `name` to `rec` in-place for virtual design size (dw, dh).
// Exact no-op (returns false) when dw == 800 && dh == 600, dimensions are invalid/sub-stock,
// name is unknown, rule is TopLeft/Untouched, or all coordinate deltas are zero.
bool ReflowMissionLayoutRecord(
    LayoutRecord& rec,
    std::string_view name,
    float dw,
    float dh
);

// Reflows every recognized LAY_MISSION_* record in [begin, end) by exact (name, nameLength).
// Exact no-op when dw == 800 && dh == 600 (zero records mutated).
MissionLayoutReflowStats ReflowMissionLayoutRecords(
    LayoutRecord* begin,
    LayoutRecord* end,
    float dw,
    float dh
);

// Reads begin (*(layout + 0x08)) and end (*(layout + 0x0C)) from a runtime Layout object
// and reflows all recognized LAY_MISSION_* records in-place.
MissionLayoutReflowStats ReflowMissionLayoutObject(
    void* layout,
    float dw,
    float dh
);

// Installs Slice 3B Part 3 LayoutLoad hook for in-memory LAY_MISSION_MAIN.lay reflow
// and S1-12 CStartSky::Render 4:3 viewport clipping when cfg.widescreenHud is true.
// Writes zero loose files to disk.
bool InstallWidescreenLayoutPatch(const Config& cfg);

// Removes the LayoutLoad and CStartSky::Render hooks and clears cached state.
void UninstallWidescreenLayoutPatch();

} // namespace bw
