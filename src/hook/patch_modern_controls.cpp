#include "hook/patch_modern_controls.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <set>

namespace bw {

namespace {

using KeymapLoadFn = int(__thiscall*)(void* self, HKEY key);
using KeymapFillDefaultsFn = int(__thiscall*)(void* self);

constexpr std::array<ActionKeyPair, kModernRemapActionCount> kModernOverrides{{
    {kActionPanLeft,        0x00000051u, 0x00000067u}, // Q / Num7
    {kActionPanRight,       0x00000045u, 0x00000069u}, // E / Num9
    {kActionTruckLeft,      0x00000041u, 0x00000025u}, // A / Left
    {kActionTruckRight,     0x00000044u, 0x00000027u}, // D / Right
    {kActionDollyIn,        0x00000057u, 0x00000026u}, // W / Up
    {kActionDollyOut,       0x00000053u, 0x00000028u}, // S / Down
    {kActionFreelook,       kMouseButtonMiddle, kKeyUnbound}, // MMB / Alt freed
    {kActionFollowMode,     kVkKeyP, kKeyUnbound},            // P (moved from Space)
    {kActionPause,          kVkSpace, kVkPause},              // Space / Pause
    {kActionSelectChar,     0x0000004Bu, kKeyUnbound}, // K
    {kActionSelectVehicle,  0x000000BCu, kKeyUnbound}, // Comma
    {kActionSelectNext,     0x00000047u, kKeyUnbound}, // G
    {kActionSelectPrevious, 0x0000004Eu, kKeyUnbound}, // N
    {kActionStop,           0x00000056u, kKeyUnbound}, // V
    {kActionLieDown,        0x0000005Au, kKeyUnbound}, // Z
    {kActionKneel,          0x00000058u, kKeyUnbound}, // X
    {kActionStandUp,        0x00000043u, kKeyUnbound}, // C
    {kActionAiPassive,      0x00000054u, kKeyUnbound}, // T
    {kActionAiDefensive,    0x00000059u, kKeyUnbound}, // Y
    {kActionAiAggressive,   0x00000055u, kKeyUnbound}, // U
    {kActionAttack,         0x00000046u, kKeyUnbound}, // F
}};

std::atomic<bool> g_installed{false};
std::atomic<ControlPreset> g_targetPreset{ControlPreset::Modern};
RetailActionKey* g_retailTable = nullptr;
std::array<ActionKeyPair, kRetailActionKeyCount> g_classicDefaults{};
std::array<ActionKeyPair, kRetailActionKeyCount> g_modernDefaults{};

void* g_keymapLoadTarget = nullptr;
std::atomic<KeymapLoadFn> g_origKeymapLoad{nullptr};

template <typename T>
T ReadField(const void* base, size_t offset) {
    T val{};
    std::memcpy(&val, static_cast<const uint8_t*>(base) + offset, sizeof(T));
    return val;
}

template <typename T>
void WriteField(void* base, size_t offset, const T& val) {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &val, sizeof(T));
}

bool ApplyPresetToRetailTable(
    RetailActionKey* table,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& preset
) {
    if (!table) {
        return false;
    }
    const size_t totalBytes = sizeof(RetailActionKey) * kRetailActionKeyCount;
    DWORD oldProtect = 0;
    if (!VirtualProtect(table, totalBytes, PAGE_READWRITE, &oldProtect)) {
        return false;
    }
    for (size_t i = 0; i < kRetailActionKeyCount; ++i) {
        table[i].primary = preset[i].primary;
        table[i].secondary = preset[i].secondary;
    }
    DWORD ignored = 0;
    VirtualProtect(table, totalBytes, oldProtect, &ignored);
    return true;
}

const ActionKeyPair* FindActionInPreset(
    const std::array<ActionKeyPair, kRetailActionKeyCount>& preset,
    uint32_t actionId
) {
    for (const auto& entry : preset) {
        if (entry.actionId == actionId) {
            return &entry;
        }
    }
    return nullptr;
}

bool IsRemappedAction(
    uint32_t actionId,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& classicDefaults,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& modernDefaults
) {
    for (size_t i = 0; i < kRetailActionKeyCount; ++i) {
        if (classicDefaults[i].actionId == actionId) {
            return classicDefaults[i].primary != modernDefaults[i].primary ||
                   classicDefaults[i].secondary != modernDefaults[i].secondary;
        }
    }
    return false;
}

bool ActionBindingsMatch(
    const RuntimeBinding* begin,
    const RuntimeBinding* end,
    const ActionKeyPair& expected
) {
    size_t primaryCount = 0;
    size_t secondaryCount = 0;
    uint32_t foundPrimary = kKeyUnbound;
    uint32_t foundSecondary = kKeyUnbound;

    for (const RuntimeBinding* it = begin; it != end; ++it) {
        if (it->actionId != expected.actionId) {
            continue;
        }
        if (it->primary != 0) {
            ++primaryCount;
            foundPrimary = it->key;
        } else {
            ++secondaryCount;
            foundSecondary = it->key;
        }
    }

    const size_t expectedPrimaryCount = (expected.primary != kKeyUnbound) ? 1u : 0u;
    const size_t expectedSecondaryCount = (expected.secondary != kKeyUnbound) ? 1u : 0u;

    if (primaryCount != expectedPrimaryCount || secondaryCount != expectedSecondaryCount) {
        return false;
    }
    if (expectedPrimaryCount == 1u && foundPrimary != expected.primary) {
        return false;
    }
    if (expectedSecondaryCount == 1u && foundSecondary != expected.secondary) {
        return false;
    }
    return true;
}

bool AllRemappedActionsMatch(
    const RuntimeBinding* begin,
    const RuntimeBinding* end,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& classicDefaults,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& modernDefaults,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& expectedDefaults
) {
    for (size_t i = 0; i < kRetailActionKeyCount; ++i) {
        if (classicDefaults[i].primary == modernDefaults[i].primary &&
            classicDefaults[i].secondary == modernDefaults[i].secondary) {
            continue;
        }
        if (!ActionBindingsMatch(begin, end, expectedDefaults[i])) {
            return false;
        }
    }
    return true;
}

bool HasKeyCollisionWithUnremappedActions(
    const RuntimeBinding* begin,
    const RuntimeBinding* end,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& classicDefaults,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& modernDefaults,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& targetDefaults
) {
    std::set<uint32_t> requiredTargetKeys;
    for (size_t i = 0; i < kRetailActionKeyCount; ++i) {
        if (classicDefaults[i].primary == modernDefaults[i].primary &&
            classicDefaults[i].secondary == modernDefaults[i].secondary) {
            continue;
        }
        if (targetDefaults[i].primary != kKeyUnbound) {
            requiredTargetKeys.insert(targetDefaults[i].primary);
        }
        if (targetDefaults[i].secondary != kKeyUnbound) {
            requiredTargetKeys.insert(targetDefaults[i].secondary);
        }
    }

    for (const RuntimeBinding* it = begin; it != end; ++it) {
        // Ignore trailing garbage / KEY_* entries outside the 67 valid AK_* action IDs.
        if (!FindActionInPreset(classicDefaults, it->actionId)) {
            continue;
        }
        if (IsRemappedAction(it->actionId, classicDefaults, modernDefaults)) {
            continue;
        }
        if (requiredTargetKeys.find(it->key) != requiredTargetKeys.end()) {
            return true;
        }
    }
    return false;
}

struct ScopedPresetRestore {
    RetailActionKey* table = nullptr;
    const std::array<ActionKeyPair, kRetailActionKeyCount>* preset = nullptr;
    bool active = false;

    ~ScopedPresetRestore() {
        if (active && table && preset) {
            ApplyPresetToRetailTable(table, *preset);
        }
    }
};

const char* MigrationStatusName(KeymapMigrationStatus status) {
    switch (status) {
        case KeymapMigrationStatus::NoOpEmpty: return "empty_registry";
        case KeymapMigrationStatus::AlreadyTarget: return "already_target";
        case KeymapMigrationStatus::MigratedToModern: return "migrated_to_modern";
        case KeymapMigrationStatus::MigratedToClassic: return "migrated_to_classic";
        case KeymapMigrationStatus::PreservedCustom: return "preserved_user_custom";
    }
    return "unknown";
}

int __fastcall HookedKeymapLoad(void* self, void* /*edx*/, HKEY key) {
    KeymapLoadFn orig = g_origKeymapLoad.load(std::memory_order_acquire);
    if (!orig) {
        return 0;
    }
    if (!self) {
        return orig(self, key);
    }

    // Temporarily clear self+0x04 (CDXEnum*) so origKeymapLoad loads the exact raw
    // registry bindings without prematurely running FillDefaults at 0x61741A / 0x6C7513.
    void* const savedDxEnum = ReadField<void*>(self, kKeymapDxEnumOffset);
    WriteField<void*>(self, kKeymapDxEnumOffset, nullptr);

    const int loadHr = orig(self, key);

    WriteField<void*>(self, kKeymapDxEnumOffset, savedDxEnum);

    if (loadHr < 0) {
        return loadHr;
    }

    const ControlPreset target = g_targetPreset.load(std::memory_order_acquire);
    const auto& activePreset = (target == ControlPreset::Modern) ? g_modernDefaults : g_classicDefaults;

    RuntimeBinding* const begin = ReadField<RuntimeBinding*>(self, kKeymapBindingsBeginOffset);
    RuntimeBinding* end = ReadField<RuntimeBinding*>(self, kKeymapBindingsEndOffset);

    const KeymapMigrationResult mig = MigrateRuntimeBindingsInPlace(
        begin,
        end,
        target,
        g_classicDefaults,
        g_modernDefaults
    );

    if (end != ReadField<RuntimeBinding*>(self, kKeymapBindingsEndOffset)) {
        WriteField<RuntimeBinding*>(self, kKeymapBindingsEndOffset, end);
    }

    BW_LOG_INFO(
        "ModernControls: KeymapLoad preset=%s status=%s updated=%zu erased=%zu needsRetailFill=%d.",
        ControlPresetName(target),
        MigrationStatusName(mig.status),
        mig.updatedEntries,
        mig.erasedEntries,
        mig.needsRetailFill ? 1 : 0
    );

    // Run retail's own FillDefaults (vtable+0x08) once when savedDxEnum was non-null,
    // matching retail 0x6C750A..0x6C751A. Mask already-bound actions temporarily so
    // FillDefaults preserves user custom binds on all remaining 48 actions (and custom
    // remapped binds) while still restoring AK_FREELOOK secondary (Alt) on modern->classic
    // rollback and filling any genuinely missing action or non-key settings.
    if (savedDxEnum != nullptr) {
        void** const vtable = ReadField<void**>(self, 0x00);
        if (vtable && vtable[kKeymapVtableFillDefaultsSlot]) {
            ScopedPresetRestore restore{g_retailTable, &activePreset, false};
            if (g_retailTable && mig.status != KeymapMigrationStatus::NoOpEmpty) {
                const auto tempTable = BuildTemporaryFillDefaultsTable(
                    begin,
                    end,
                    activePreset,
                    mig.needsRetailFill
                );
                if (ApplyPresetToRetailTable(g_retailTable, tempTable)) {
                    restore.active = true;
                }
            }

            const auto fillDefaults = reinterpret_cast<KeymapFillDefaultsFn>(
                vtable[kKeymapVtableFillDefaultsSlot]
            );
            return fillDefaults(self);
        }
    }

    return loadHr;
}

} // namespace

std::optional<uint32_t> DecodeAndCrossCheckKeymapTableVa(
    const uint8_t* getDefaultsBytes,
    size_t getDefaultsSize,
    const uint8_t* loadTableBytes,
    size_t loadTableSize
) {
    if (!getDefaultsBytes || !loadTableBytes) {
        return std::nullopt;
    }
    if (getDefaultsSize < sig::kKeymapGetDefaultsTableImmOffset + sizeof(uint32_t) ||
        loadTableSize < sig::kKeymapLoadTableImmOffset + sizeof(uint32_t)) {
        return std::nullopt;
    }
    if (getDefaultsBytes[0] != 0xB8u || loadTableBytes[0] != 0xBFu) {
        return std::nullopt;
    }

    uint32_t vaFromGetDefaults = 0;
    uint32_t vaFromLoadTable = 0;
    std::memcpy(&vaFromGetDefaults, getDefaultsBytes + sig::kKeymapGetDefaultsTableImmOffset, sizeof(uint32_t));
    std::memcpy(&vaFromLoadTable, loadTableBytes + sig::kKeymapLoadTableImmOffset, sizeof(uint32_t));

    if (vaFromGetDefaults == 0 || vaFromGetDefaults != vaFromLoadTable) {
        return std::nullopt;
    }
    return vaFromGetDefaults;
}

bool ValidateRetailActionTable(const RetailActionKey* table, size_t count) {
    if (!table || count != kRetailActionKeyCount) {
        return false;
    }

    std::set<uint32_t> seenActionIds;
    for (size_t i = 0; i < count; ++i) {
        if (!table[i].name) {
            return false;
        }
        if (std::strncmp(table[i].name, "AK_", 3) != 0) {
            return false;
        }
        if (!seenActionIds.insert(table[i].actionId).second) {
            return false;
        }
    }

    // Verify known sentinel entries across the table.
    auto checkSentinel = [&](size_t idx, uint32_t expectedId, const char* expectedName) {
        return idx < count &&
               table[idx].actionId == expectedId &&
               std::strcmp(table[idx].name, expectedName) == 0;
    };

    return checkSentinel(0, kActionPanLeft, "AK_PANLEFT") &&
           checkSentinel(12, kActionFreelook, "AK_FREELOOK") &&
           checkSentinel(28, kActionSelectChar, "AK_SELECT_CHAR") &&
           checkSentinel(50, kActionThrow, "AK_THROW") &&
           checkSentinel(60, kActionAttack, "AK_ATTACK") &&
           checkSentinel(66, kActionMinimapSendPing, "AK_MINIMAP_SENDPING");
}

const std::array<ActionKeyPair, kModernRemapActionCount>& GetModernRemapOverrides() {
    return kModernOverrides;
}

std::array<ActionKeyPair, kRetailActionKeyCount> BuildModernPresetDefaults(
    const std::array<ActionKeyPair, kRetailActionKeyCount>& classicDefaults
) {
    auto modern = classicDefaults;
    for (const auto& ov : kModernOverrides) {
        for (auto& entry : modern) {
            if (entry.actionId == ov.actionId) {
                entry.primary = ov.primary;
                entry.secondary = ov.secondary;
                break;
            }
        }
    }
    return modern;
}

bool HasZeroKeyConflicts(
    const std::array<ActionKeyPair, kRetailActionKeyCount>& preset,
    size_t* boundCountOut
) {
    std::set<uint32_t> seenKeys;
    size_t boundCount = 0;
    bool ok = true;

    for (const auto& entry : preset) {
        if (entry.primary != kKeyUnbound) {
            ++boundCount;
            if (!seenKeys.insert(entry.primary).second) {
                ok = false;
            }
        }
        if (entry.secondary != kKeyUnbound) {
            ++boundCount;
            if (!seenKeys.insert(entry.secondary).second) {
                ok = false;
            }
        }
    }

    if (boundCountOut) {
        *boundCountOut = boundCount;
    }
    return ok;
}

KeymapMigrationResult MigrateRuntimeBindingsInPlace(
    RuntimeBinding* begin,
    RuntimeBinding*& end,
    ControlPreset targetPreset,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& classicDefaults,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& modernDefaults
) {
    KeymapMigrationResult result{};
    if (!begin || !end || end < begin) {
        result.status = KeymapMigrationStatus::NoOpEmpty;
        return result;
    }

    size_t validCount = 0;
    for (const RuntimeBinding* it = begin; it != end; ++it) {
        if (FindActionInPreset(classicDefaults, it->actionId) != nullptr) {
            ++validCount;
        }
    }
    if (validCount == 0) {
        result.status = KeymapMigrationStatus::NoOpEmpty;
        return result;
    }

    const auto& targetDefaults =
        (targetPreset == ControlPreset::Modern) ? modernDefaults : classicDefaults;
    const auto& sourceDefaults =
        (targetPreset == ControlPreset::Modern) ? classicDefaults : modernDefaults;

    if (AllRemappedActionsMatch(begin, end, classicDefaults, modernDefaults, targetDefaults)) {
        result.status = KeymapMigrationStatus::AlreadyTarget;
        return result;
    }

    if (!AllRemappedActionsMatch(begin, end, classicDefaults, modernDefaults, sourceDefaults)) {
        result.status = KeymapMigrationStatus::PreservedCustom;
        return result;
    }

    if (HasKeyCollisionWithUnremappedActions(
            begin, end, classicDefaults, modernDefaults, targetDefaults)) {
        result.status = KeymapMigrationStatus::PreservedCustom;
        return result;
    }

    if (targetPreset == ControlPreset::Modern) {
        // Classic -> Modern: update remapped actions in-place, erase AK_FREELOOK secondary (Alt)
        // in-place, and signal retail FillDefaults to add AK_PAUSE secondary (Pause) via retail's allocator.
        RuntimeBinding* it = begin;
        while (it < end) {
            if (it->actionId == kActionFreelook && it->primary == 0) {
                const size_t tailCount = static_cast<size_t>(end - (it + 1));
                if (tailCount > 0) {
                    std::memmove(it, it + 1, tailCount * sizeof(RuntimeBinding));
                }
                --end;
                ++result.erasedEntries;
                continue;
            }

            if (IsRemappedAction(it->actionId, classicDefaults, modernDefaults)) {
                const ActionKeyPair* dst = FindActionInPreset(modernDefaults, it->actionId);
                if (dst) {
                    const uint32_t newKey = (it->primary != 0) ? dst->primary : dst->secondary;
                    if (newKey != kKeyUnbound && it->key != newKey) {
                        it->key = newKey;
                        ++result.updatedEntries;
                    }
                }
            }
            ++it;
        }

        result.status = KeymapMigrationStatus::MigratedToModern;
        result.needsRetailFill = true;
        return result;
    }

    // Modern -> Classic: update remapped actions in-place, erase AK_PAUSE secondary (Pause)
    // in-place, and signal retail FillDefaults to restore AK_FREELOOK secondary (Alt).
    RuntimeBinding* it = begin;
    while (it < end) {
        if (it->actionId == kActionPause && it->primary == 0) {
            const size_t tailCount = static_cast<size_t>(end - (it + 1));
            if (tailCount > 0) {
                std::memmove(it, it + 1, tailCount * sizeof(RuntimeBinding));
            }
            --end;
            ++result.erasedEntries;
            continue;
        }
        if (it->actionId != kActionFreelook &&
            IsRemappedAction(it->actionId, classicDefaults, modernDefaults)) {
            const ActionKeyPair* dst = FindActionInPreset(classicDefaults, it->actionId);
            if (dst) {
                const uint32_t newKey = (it->primary != 0) ? dst->primary : dst->secondary;
                if (newKey != kKeyUnbound && it->key != newKey) {
                    it->key = newKey;
                    ++result.updatedEntries;
                }
            }
        }
        ++it;
    }

    result.status = KeymapMigrationStatus::MigratedToClassic;
    result.needsRetailFill = true;
    return result;
}

std::array<ActionKeyPair, kRetailActionKeyCount> BuildTemporaryFillDefaultsTable(
    const RuntimeBinding* begin,
    const RuntimeBinding* end,
    const std::array<ActionKeyPair, kRetailActionKeyCount>& activePreset,
    bool allowSecondaryFillForTarget
) {
    auto masked = activePreset;
    if (!begin || !end || end <= begin) {
        return masked;
    }

    std::set<uint32_t> boundActionIds;
    for (const RuntimeBinding* it = begin; it != end; ++it) {
        boundActionIds.insert(it->actionId);
    }

    for (auto& entry : masked) {
        const bool isSecondaryRestoreTarget =
            allowSecondaryFillForTarget &&
            entry.secondary != kKeyUnbound &&
            (entry.actionId == kActionFreelook || entry.actionId == kActionPause);
        if (isSecondaryRestoreTarget) {
            continue;
        }
        if (boundActionIds.find(entry.actionId) != boundActionIds.end()) {
            entry.primary = kKeyUnbound;
            entry.secondary = kKeyUnbound;
        }
    }

    return masked;
}

bool InstallModernControlsPatch(const Config& cfg) {
    if (!cfg.enabled) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto getDefaultsAddr = ScanModuleSectionUnique(
        exeBase, sig::kKeymapGetDefaults.section, sig::kKeymapGetDefaults.pattern);
    const auto loadTableAddr = ScanModuleSectionUnique(
        exeBase, sig::kKeymapLoadTable.section, sig::kKeymapLoadTable.pattern);
    const auto keymapLoadAddr =
        ScanModuleSectionUnique(exeBase, sig::kKeymapLoad.section, sig::kKeymapLoad.pattern);
    const auto dataSection = FindModuleSection(exeBase, ".data");

    if (!getDefaultsAddr || !loadTableAddr || !keymapLoadAddr || !dataSection) {
        BW_LOG_WARN(
            "ModernControls: failed to resolve required signatures (GET_DEF=%d, LOAD_TBL=%d, LOAD=%d, DATA=%d).",
            getDefaultsAddr.has_value() ? 1 : 0,
            loadTableAddr.has_value() ? 1 : 0,
            keymapLoadAddr.has_value() ? 1 : 0,
            dataSection.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const auto decodedTableVa = DecodeAndCrossCheckKeymapTableVa(
        reinterpret_cast<const uint8_t*>(*getDefaultsAddr),
        16u,
        reinterpret_cast<const uint8_t*>(*loadTableAddr),
        16u
    );
    if (!decodedTableVa) {
        BW_LOG_ERROR("ModernControls: keymap table VA cross-check failed.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const uintptr_t dataStart = reinterpret_cast<uintptr_t>(dataSection->start);
    const uintptr_t dataEnd = dataStart + dataSection->size;
    const uintptr_t tableAddr = static_cast<uintptr_t>(*decodedTableVa);
    const size_t tableBytes = sizeof(RetailActionKey) * kRetailActionKeyCount;
    if (tableAddr < dataStart || tableAddr + tableBytes > dataEnd) {
        BW_LOG_ERROR(
            "ModernControls: decoded keymap table VA 0x%08X lies outside .data [0x%08X, 0x%08X).",
            static_cast<unsigned>(tableAddr),
            static_cast<unsigned>(dataStart),
            static_cast<unsigned>(dataEnd)
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    auto* const table = reinterpret_cast<RetailActionKey*>(tableAddr);
    if (!ValidateRetailActionTable(table, kRetailActionKeyCount)) {
        BW_LOG_ERROR(
            "ModernControls: sentinel validation failed for 67-entry retail table at 0x%08X.",
            static_cast<unsigned>(tableAddr)
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    for (size_t i = 0; i < kRetailActionKeyCount; ++i) {
        g_classicDefaults[i] = ActionKeyPair{
            table[i].actionId,
            table[i].primary,
            table[i].secondary
        };
    }
    g_modernDefaults = BuildModernPresetDefaults(g_classicDefaults);

    size_t modernBoundSlots = 0;
    if (!HasZeroKeyConflicts(g_modernDefaults, &modernBoundSlots)) {
        BW_LOG_ERROR("ModernControls: internal conflict check failed for modern preset.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_retailTable = table;
    g_targetPreset.store(cfg.controls.controlPreset, std::memory_order_release);

    const auto& initialPreset =
        (cfg.controls.controlPreset == ControlPreset::Modern) ? g_modernDefaults : g_classicDefaults;
    if (!ApplyPresetToRetailTable(g_retailTable, initialPreset)) {
        BW_LOG_ERROR(
            "ModernControls: failed to write preset %s to retail table 0x%08X.",
            ControlPresetName(cfg.controls.controlPreset),
            static_cast<unsigned>(tableAddr)
        );
        g_retailTable = nullptr;
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    void* const target = reinterpret_cast<void*>(*keymapLoadAddr);
    void* orig = nullptr;
    const MH_STATUS createSt = MH_CreateHook(
        target,
        reinterpret_cast<void*>(&HookedKeymapLoad),
        &orig
    );
    if (createSt != MH_OK) {
        BW_LOG_ERROR("ModernControls: MH_CreateHook(KeymapLoad) failed: %d", static_cast<int>(createSt));
        ApplyPresetToRetailTable(g_retailTable, g_classicDefaults);
        g_retailTable = nullptr;
        g_installed.store(false, std::memory_order_release);
        return false;
    }
    g_keymapLoadTarget = target;
    g_origKeymapLoad.store(reinterpret_cast<KeymapLoadFn>(orig), std::memory_order_release);

    const MH_STATUS enableSt = MH_EnableHook(target);
    if (enableSt != MH_OK) {
        BW_LOG_ERROR("ModernControls: MH_EnableHook(KeymapLoad) failed: %d", static_cast<int>(enableSt));
        MH_RemoveHook(target);
        g_keymapLoadTarget = nullptr;
        g_origKeymapLoad.store(nullptr, std::memory_order_release);
        ApplyPresetToRetailTable(g_retailTable, g_classicDefaults);
        g_retailTable = nullptr;
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    BW_LOG_INFO(
        "ModernControls: installed (ControlPreset=%s, Table=0x%08X, KeymapLoad=0x%08X, ModernBoundSlots=%zu).",
        ControlPresetName(cfg.controls.controlPreset),
        static_cast<unsigned>(tableAddr),
        static_cast<unsigned>(*keymapLoadAddr),
        modernBoundSlots
    );
    return true;
}

void UninstallModernControlsPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    if (g_keymapLoadTarget) {
        MH_DisableHook(g_keymapLoadTarget);
        MH_RemoveHook(g_keymapLoadTarget);
        g_keymapLoadTarget = nullptr;
    }
    g_origKeymapLoad.store(nullptr, std::memory_order_release);

    if (g_retailTable) {
        ApplyPresetToRetailTable(g_retailTable, g_classicDefaults);
        g_retailTable = nullptr;
    }
}

} // namespace bw
