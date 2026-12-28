#pragma once

#include "common/bw_config.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace bw {

inline constexpr size_t kRetailActionKeyCount = 67;
inline constexpr size_t kModernRemapActionCount = 21;
inline constexpr uint32_t kKeyUnbound = 0xFFFFFFFFu;
inline constexpr uint32_t kMouseButtonMiddle = 0x80000002u;
inline constexpr uint32_t kVkAlt = 0x00000012u;
inline constexpr uint32_t kVkPause = 0x00000013u;
inline constexpr uint32_t kVkSpace = 0x00000020u;
inline constexpr uint32_t kVkKeyP = 0x00000050u;

// Well-known retail action IDs (identical in RU & EN v1.1.2.178).
inline constexpr uint32_t kActionPanLeft = 0x00000067u;
inline constexpr uint32_t kActionPanRight = 0x00000069u;
inline constexpr uint32_t kActionTruckLeft = 0x00000064u;
inline constexpr uint32_t kActionTruckRight = 0x00000066u;
inline constexpr uint32_t kActionDollyIn = 0x00000068u;
inline constexpr uint32_t kActionDollyOut = 0x00000062u;
inline constexpr uint32_t kActionFreelook = 0x80000002u;
inline constexpr uint32_t kActionFollowMode = 0x00000020u;
inline constexpr uint32_t kActionPause = 0x00000419u;
inline constexpr uint32_t kActionSelectChar = 0x00000407u;
inline constexpr uint32_t kActionSelectVehicle = 0x00000408u;
inline constexpr uint32_t kActionSelectAll = 0x00000409u;
inline constexpr uint32_t kActionSelectNext = 0x00000405u;
inline constexpr uint32_t kActionSelectPrevious = 0x00000406u;
inline constexpr uint32_t kActionStop = 0x000003E8u;
inline constexpr uint32_t kActionLieDown = 0x000003E9u;
inline constexpr uint32_t kActionKneel = 0x000003EAu;
inline constexpr uint32_t kActionStandUp = 0x000003EBu;
inline constexpr uint32_t kActionAiPassive = 0x000003ECu;
inline constexpr uint32_t kActionAiDefensive = 0x000003EDu;
inline constexpr uint32_t kActionAiAggressive = 0x000003EEu;
inline constexpr uint32_t kActionThrow = 0x000003F1u;
inline constexpr uint32_t kActionAttack = 0x000003F2u;
inline constexpr uint32_t kActionReload = 0x000003F3u;
inline constexpr uint32_t kActionMinimapSendPing = 0x0000042Au;

// Verified retail settings object offsets (identical in RU & EN v1.1.2.178).
inline constexpr size_t kKeymapVtableFillDefaultsSlot = 2; // vtable + 0x08
inline constexpr size_t kKeymapDxEnumOffset = 0x04;
inline constexpr size_t kKeymapBindingsBeginOffset = 0xB4;
inline constexpr size_t kKeymapBindingsEndOffset = 0xB8;

// Exact ABI of one entry in the 67-entry retail default keymap table (0x865820).
struct RetailActionKey {
    uint32_t actionId = 0;
    const char* name = nullptr;
    uint32_t primary = kKeyUnbound;
    uint32_t secondary = kKeyUnbound;
};
static_assert(sizeof(RetailActionKey) == 0x10, "RetailActionKey must be 16 bytes");

// Exact ABI of one entry in the runtime binding vector at [self+0xB4, self+0xB8).
struct RuntimeBinding {
    uint32_t key = 0;
    uint32_t actionId = 0;
    uint8_t primary = 0;
    uint8_t pad[3]{};
};
static_assert(sizeof(RuntimeBinding) == 0x0C, "RuntimeBinding must be 12 bytes");

struct ActionKeyPair {
    uint32_t actionId = 0;
    uint32_t primary = kKeyUnbound;
    uint32_t secondary = kKeyUnbound;
};

enum class KeymapMigrationStatus {
    NoOpEmpty,
    AlreadyTarget,
    MigratedToModern,
    MigratedToClassic,
    PreservedCustom,
};

struct KeymapMigrationResult {
    KeymapMigrationStatus status = KeymapMigrationStatus::NoOpEmpty;
    bool needsRetailFill = false;
    size_t updatedEntries = 0;
    size_t erasedEntries = 0;
};

// Decodes and cross-checks the 32-bit VA of the 67-entry retail action table from
// KEYMAP_GET_DEFAULTS (B8 imm32) and KEYMAP_LOAD_TABLE (BF imm32).
std::optional<uint32_t> DecodeAndCrossCheckKeymapTableVa(
    const uint8_t* getDefaultsBytes,
    size_t getDefaultsSize,
    const uint8_t* loadTableBytes,
    size_t loadTableSize
);

// Validates sentinel entries, non-null AK_* names, and unique action IDs in the 67-entry table.
bool ValidateRetailActionTable(const RetailActionKey* table, size_t count);

// Returns the immutable 21-action modern remap overrides.
const std::array<ActionKeyPair, kModernRemapActionCount>& GetModernRemapOverrides();

// Builds the full 67-entry modern default preset by applying the 21-action remap onto
// a snapshotted 67-entry classic table.
std::array<ActionKeyPair, kRetailActionKeyCount> BuildModernPresetDefaults(
    const std::array<ActionKeyPair, kRetailActionKeyCount>& classicDefaults
);

// Verifies that every bound slot across the 67-entry preset is unique (zero key conflicts).
// Writes the total number of bound slots to `boundCountOut` when non-null.
bool HasZeroKeyConflicts(
    const std::array<ActionKeyPair, kRetailActionKeyCount>& preset,
    size_t* boundCountOut = nullptr
);

// Pure zero-allocation in-place migration for the runtime binding vector [begin, end).
// Ignores trailing non-AK_* entries (e.g. vanilla KEY_* loop artifacts) while preserving them.
// - target == Modern: upgrades pure classic remapped actions in-place and erases AK_FREELOOK
//   secondary (Alt) in-place by shifting left and decrementing `end`.
// - target == Classic: rolls back pure modern remapped actions in-place and sets
//   needsRetailFill=true so retail FillDefaults natively restores AK_FREELOOK secondary (Alt).
// - Preserves user customizations and aborts safely on any key collision with the other 48 actions.
KeymapMigrationResult MigrateRuntimeBindingsInPlace(
    RuntimeBinding* begin,
    RuntimeBinding*& end,
    ControlPreset targetPreset,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& classicDefaults,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& modernDefaults
);

// Builds a temporary 67-entry default table for retail FillDefaults immediately after KeymapLoad:
// masks out primary/secondary for any action that already has >= 1 binding in [begin, end),
// except secondary-restoration targets (AK_PAUSE on classic -> modern, AK_FREELOOK on modern -> classic)
// when `allowSecondaryFillForTarget` is true.
std::array<ActionKeyPair, kRetailActionKeyCount> BuildTemporaryFillDefaultsTable(
    const RuntimeBinding* begin,
    const RuntimeBinding* end,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& activePreset,
    bool allowSecondaryFillForTarget
);

// Installs modern controls table patching and KeymapLoad reversible migration hook.
bool InstallModernControlsPatch(const Config& cfg);

// Removes KeymapLoad hook and restores the original classic 67-entry table in memory.
void UninstallModernControlsPatch();

} // namespace bw
