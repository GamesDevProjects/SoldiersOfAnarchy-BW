#pragma once

#include "common/bw_char_pose.h"

#include <windows.h>

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace bw::dx7 {

inline constexpr uint64_t kCharManifestHotReloadIntervalMs = 500u;

// Maps combat rig name ("con_mann", "con_frau", "nitro_man", "monk", "unbornknight")
// case-insensitively to its rigId [0..4].
bool TryParseCharRigName(std::string_view name, uint32_t& outRigId) noexcept;
const char* CharRigName(uint32_t rigId) noexcept;

struct CharRigManifestEntry {
    bool defined = false;
    uint32_t rigId = 0u;
    std::string rigName;
    std::string meshPath;
    std::string animBankPath;
    std::string attachBeretPath;
    std::string attachNvgPath;
    std::string attachLonghairPath;
    std::string attachBeardPath;
    std::string attachCoatPath;
    std::string attachCowlPath;
    std::string attachGlassesPath;
    std::string defaultBodyMatKey;
    uint32_t defaultBodyMatHash = 0u;
    std::string defaultHeadMatKey;
    uint32_t defaultHeadMatHash = 0u;
    float scale = 1.0f; // clamped [0.05, 10.0]
};

struct CharMaterialManifestEntry {
    std::string key;
    uint32_t keyHash = 0u; // bw::CharKeyHash(key)
    std::string albedoPath;
    std::string normalPath;    // direct normal or resolved via normal_ref
    std::string normalRefKey;  // raw normal_ref key when specified
    uint32_t normalRefHash = 0u;
    std::string ormPath;       // direct orm or resolved via orm_ref
    std::string ormRefKey;     // raw orm_ref key when specified
    uint32_t ormRefHash = 0u;
    float roughness = 1.0f;    // clamped [0.04, 2.0]
    float metallic = 0.0f;     // clamped [0.0, 1.0]
    float emissiveScale = 0.0f; // clamped [0.0, 8.0]
};

struct CharManifestData {
    std::array<CharRigManifestEntry, kBwCharRigCount> rigs{};
    std::unordered_map<uint32_t, CharMaterialManifestEntry> materials;
    uint32_t resolvedNormalRefs = 0u;
    uint32_t resolvedOrmRefs = 0u;
    uint32_t rejectedCycles = 0u;

    bool HasAnyEnabledRig() const noexcept;
    size_t GetDefinedRigCount() const noexcept;
    const CharRigManifestEntry* FindRig(uint32_t rigId) const noexcept;
    const CharMaterialManifestEntry* FindMaterial(uint32_t keyHash) const noexcept;
    const CharMaterialManifestEntry* FindMaterialByKey(std::string_view key) const noexcept;
};

// Pure logical path validator (normalizes '\' -> '/', rejects traversal '..', drive letters,
// leading/trailing slashes, and invalid path characters).
bool ValidateCharAssetPath(std::string_view rawPath, std::string& outNormalized);

// Pure parser for bw_assets/characters/manifest.ini (exposed for unit tests).
// Resolves normal_ref and orm_ref references cleanly while guarding against cycles.
CharManifestData ParseCharManifestText(const std::string& text);

// Thread-safe hot-reloadable registry for bw_assets/characters/manifest.ini.
// Returns empty/disabled cleanly when manifest.ini is absent.
class Dx7CharManifest final {
public:
    Dx7CharManifest() = default;
    ~Dx7CharManifest() = default;

    Dx7CharManifest(const Dx7CharManifest&) = delete;
    Dx7CharManifest& operator=(const Dx7CharManifest&) = delete;

    // Loads from <baseDir>\bw_assets\characters\manifest.ini.
    // Returns true if manifest exists and was loaded; false if absent (leaves empty/disabled cleanly).
    bool LoadFromBaseDir(const std::wstring& baseDir);

    // Loads from an explicit manifest.ini file path.
    bool LoadFromPath(const std::wstring& manifestPath);

    // Re-reads manifest if file timestamp or size changed (or appeared/disappeared).
    // Returns true if the loaded manifest state changed, false if unchanged.
    bool ReloadIfChanged();

    // Throttled variant for per-frame render-loop polling (~500 ms default interval).
    bool ReloadIfChangedThrottled(
        uint64_t nowTickMs,
        uint64_t intervalMs = kCharManifestHotReloadIntervalMs
    );

    bool IsEnabled() const noexcept;
    size_t GetRigCount() const noexcept;
    size_t GetMaterialCount() const noexcept;
    uint32_t GetRejectedCycleCount() const noexcept;

    bool FindRig(uint32_t rigId, CharRigManifestEntry& outRig) const;
    bool FindMaterial(uint32_t keyHash, CharMaterialManifestEntry& outMaterial) const;
    bool FindMaterialByKey(std::string_view key, CharMaterialManifestEntry& outMaterial) const;

    void Reset() noexcept;

private:
    bool ReloadLocked();

    mutable std::mutex mutex_;
    std::wstring manifestPath_;
    bool loadedOnce_ = false;
    bool hasFile_ = false;
    FILETIME lastWriteTime_{};
    uint64_t lastFileSize_ = 0u;
    uint64_t lastCheckTickMs_ = 0u;
    CharManifestData data_{};
};

} // namespace bw::dx7
