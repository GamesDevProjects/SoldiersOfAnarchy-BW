#pragma once

#include "common/bw_config.h"
#include "common/bw_dx7_bridge_abi.h"

#include <cstddef>
#include <cstdint>

namespace bw {

// Exact MSVC6 std::list<void*> node ABI (12 bytes, sentinel-headed circular doubly-linked list).
struct RetailVisibilityNode {
    const RetailVisibilityNode* next = nullptr;
    const RetailVisibilityNode* prev = nullptr;
    const void* value = nullptr;
};
static_assert(sizeof(RetailVisibilityNode) == 12u, "RetailVisibilityNode must be 12 bytes");

// Exact MSVC6 std::list<void*> header fields stored at obj+0xE8/+0xEC and obj+0x190/+0x194.
struct RetailVisibilityList {
    const RetailVisibilityNode* head = nullptr;
    uint32_t size = 0u;
};
static_assert(sizeof(RetailVisibilityList) == 8u, "RetailVisibilityList must be 8 bytes");

// Verified retail structure offsets (identical in RU & EN v1.1.2.178).
inline constexpr size_t kObjectLibraryVecBeginOffset = 0x6Cu;
inline constexpr size_t kObjectLibraryVecEndOffset   = 0x70u;

inline constexpr size_t kPlayerLibraryCachedLocalOffset = 0x18u;
inline constexpr size_t kPlayerLibraryVecBeginOffset    = 0x20u;
inline constexpr size_t kPlayerLibraryVecEndOffset      = 0x24u;
inline constexpr size_t kPlayerIsLocalFlagOffset        = 0x48u;

inline constexpr size_t kLootObjTypeIdOffset          = 0x08u;
inline constexpr size_t kLootObjPosXOffset            = 0x54u;
inline constexpr size_t kLootObjPosYOffset            = 0x58u;
inline constexpr size_t kLootObjPosZOffset            = 0x5Cu;
inline constexpr size_t kLootObjActiveFlagOffset      = 0xB4u;
inline constexpr size_t kLootObjVisibleFlagOffset     = 0xB5u;
inline constexpr size_t kLootObjVisibilityListOffset  = 0xE8u;
inline constexpr size_t kLootObjItemPayloadOffset     = 0x178u;
inline constexpr size_t kLootObjExclusionListOffset   = 0x190u;
inline constexpr size_t kLootObjCrateItemsBeginOffset = 0x1B0u;
inline constexpr size_t kLootObjCrateItemsEndOffset   = 0x1B4u;

// Strict type whitelist & documented excluded explosive types.
inline constexpr uint32_t kLootObjTypeGroundItem      = 0x05u; // CY2KKIAdd
inline constexpr uint32_t kLootObjTypeSupplyCrate     = 0x0Bu; // CY2KKIBox
inline constexpr uint32_t kLootObjTypeMine            = 0x0Au; // Excluded
inline constexpr uint32_t kLootObjTypeTimeBomb        = 0x0Cu; // Excluded
inline constexpr uint32_t kLootObjTypeFollowMine      = 0x10u; // Excluded
inline constexpr uint32_t kLootObjTypeFollowMineDecoy = 0x11u; // Excluded

// Strict traversal bounds (fail-closed on oversized/corrupt structures).
inline constexpr uint32_t kMaxVisibilityListNodes     = 256u;
inline constexpr size_t   kMaxPlayerLibraryEntries    = 64u;
inline constexpr size_t   kMaxObjectLibraryEntries    = 65536u;
inline constexpr size_t   kMaxCrateItemEntries        = 4096u;

// World-space Z lifts applied to marker anchors so indicators sit cleanly above ground/crates.
inline constexpr float kLootMarkerItemZLift  = 0.45f;
inline constexpr float kLootMarkerCrateZLift = 0.85f;

// Pure gating context for pre-WorldEnd loot marker collection.
struct LootHighlightGateContext {
    dx7_bridge::SceneMode sceneMode = dx7_bridge::SceneMode::Unknown;
    bool featureEnabled = false;
    bool windowForeground = false;
    bool hasMission = false;
    bool missionHotkeyAllowed = false;
    bool highlightKeyHeld = false;
};

// Returns true strictly when all runtime gating requirements pass.
bool ShouldCollectLootMarkers(const LootHighlightGateContext& ctx) noexcept;

// Bounded read-only verifier & membership check for an MSVC6 sentinel circular doubly-linked list.
// Returns true iff the list structure is 100% valid (head != nullptr, size <= 256, unbroken
// bidirectional links, exact node count returning to head); sets outFound accordingly.
// Returns false (fail-closed) on any null, broken backlink, cycle, or size mismatch.
bool ValidateAndSearchVisibilityList(
    const RetailVisibilityList* list,
    const void* needle,
    bool& outFound
) noexcept;

// Convenience wrapper returning true iff the list is structurally valid AND contains needle.
bool VisibilityListContains(const RetailVisibilityList* list, const void* needle) noexcept;

// Read-only local player resolver from PlayerLibrary ([+0x20, +0x24), unique [player+0x48] == 1,
// cross-checked against non-null cached pointer at [+0x18]). Fails closed (nullptr) on 0, >1,
// mismatch, or invalid/unbounded vector.
const void* ResolveLocalPlayer(const void* playerLibrary) noexcept;

// Pure read-only FoW-safe loot marker collector operating on live or synthetic retail structures.
// Strictly accepts only type 0x05 (CY2KKIAdd with payload) and 0x0B (non-empty CY2KKIBox),
// excludes all mines/bombs and hidden/excluded/corrupt objects, and caps output cleanly at
// min(maxMarkers, dx7_bridge::kMaxSubmittedLootMarkers).
uint32_t CollectVisibleLootMarkers(
    const void* objectLibrary,
    const void* playerLibrary,
    BwDx7LootMarker* outMarkers,
    uint32_t maxMarkers
) noexcept;

// Resolves RU+EN library slots and registers the independent PreWorldEndLootCallback.
bool InstallLootHighlightPatch(const Config& cfg);

// Unregisters callbacks, clears cached slot addresses, and submits an empty marker list.
void UninstallLootHighlightPatch();

} // namespace bw
