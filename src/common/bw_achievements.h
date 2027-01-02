#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace bw {

enum class AchievementCategory : uint8_t {
    General  = 0u,
    Missions = 1u,
};

enum class AchievementId : uint32_t {
    // A. Gameplay Mechanics & Skill Mastery (11)
    MechNoFlyZone      = 0u,
    MechSilentBlade    = 1u,
    MechWallClimber    = 2u,
    MechSapperTrap     = 3u,
    MechDefusalExpert  = 4u,
    MechSmokeScreen    = 5u,
    MechFlyHigh        = 6u,
    MechFireStarter    = 7u,
    MechSpotterSniper  = 8u,
    MechGrenadeStrike  = 9u,
    MechCleanHijack    = 10u,

    // B. Hidden Secrets, Exploration & Replayability (8)
    MissGhostsAndDemons = 11u,
    MissM1Hermit        = 12u,
    MissM3ContainerCar  = 13u,
    MissM4BothSides     = 14u,
    MissM7LastTiger     = 15u,
    MissM7Bm21Snatch    = 16u,
    MissM8aPerfectCover = 17u,
    MissAllEndings      = 18u,

    // C. Comedy & Mischief Gags (5)
    JokeTutFriendlyFire   = 19u,
    JokeTutImpatientPilot = 20u,
    JokeM1EnjoyTheWalk    = 21u,
    JokeM7BeepingNoise    = 22u,
    JokeToughChurch       = 23u,

    Count = 24u,
};

inline constexpr uint32_t kAchievementCount = static_cast<uint32_t>(AchievementId::Count);
inline constexpr uint32_t kAchievementsSchemaVersion = 1u;
inline constexpr const char* kAchievementsLauncherGameId = "soldiers-of-anarchy-bw";

struct AchievementDef {
    AchievementId id;
    const char* apiName;
    AchievementCategory category;
    const char* missionLeaf;      // nullptr for general / any SP mission
    const char* missionLabelEn;   // nullptr for general
    const char* missionLabelRu;   // nullptr for general
    const char* titleEn;
    const char* titleRu;
    const char* hintEn;
    const char* hintRu;
    uint32_t progressMax;
    uint32_t iconIndex;
};

struct AchievementRecord {
    bool unlocked = false;
    uint64_t unlockedAt = 0u; // UTC Unix epoch seconds (0 if locked)
    uint32_t progress = 0u;
    uint32_t mask = 0u;       // Optional bitmask for cross-mission/ending achievements
};

// Returns static catalog metadata for all 24 achievements.
const AchievementDef* GetAchievementCatalog(uint32_t& outCount) noexcept;
const AchievementDef* GetAchievementDef(AchievementId id) noexcept;
std::optional<AchievementId> FindAchievementByApiName(const std::string& apiName) noexcept;
const char* AchievementCategorySlug(AchievementCategory category) noexcept;

// Resolves canonical profile directory matching BWLauncher's bw.env.profile_dir("soldiers-of-anarchy-bw"):
//   <Documents>\My Games\soldiers-of-anarchy-bw
std::wstring ResolveAchievementsProfileDirW();
std::wstring ResolveDefaultAchievementsPathW();

// Builds `<savePath>.ach.json` sidecar path for per-mission transient state persistence.
std::wstring BuildAchievementSidecarPathW(const std::wstring& savePath);

// Converts a wide Windows path/string to UTF-8 for safe narrow logging (avoids %ls C-locale failures).
std::string WidePathToUtf8(const std::wstring& wide);

// Abstract backend interface (Steamworks / GOG Galaxy ready).
class IAchievementBackend {
public:
    virtual ~IAchievementBackend() = default;

    virtual bool Load() = 0;
    virtual bool Save() = 0;
    virtual bool Unlock(AchievementId id) = 0;
    virtual bool AddProgress(AchievementId id, uint32_t delta) = 0;
    virtual bool SetBitmaskBit(AchievementId id, uint32_t bitIndex) = 0;
    virtual bool IsUnlocked(AchievementId id) const = 0;
    virtual AchievementRecord GetRecord(AchievementId id) const = 0;
    virtual uint32_t GetUnlockedCount() const = 0;
};

// Local JSON backend persisting schema_version 1 state to Documents\My Games\soldiers-of-anarchy-bw\achievements.json.
class LocalJsonAchievementBackend final : public IAchievementBackend {
public:
    explicit LocalJsonAchievementBackend(std::wstring storagePath = ResolveDefaultAchievementsPathW());

    const std::wstring& StoragePath() const noexcept { return storagePath_; }
    bool IsReadOnlyPreservation() const noexcept;

    bool Load() override;
    bool Save() override;
    bool Unlock(AchievementId id) override;
    bool AddProgress(AchievementId id, uint32_t delta) override;
    bool SetBitmaskBit(AchievementId id, uint32_t bitIndex) override;
    bool IsUnlocked(AchievementId id) const override;
    AchievementRecord GetRecord(AchievementId id) const override;
    uint32_t GetUnlockedCount() const override;

    // Pure serialization helpers (unit-tested directly without filesystem side effects).
    static std::string SerializeRecordsToJson(const AchievementRecord (&records)[kAchievementCount]);
    static bool ParseRecordsFromJson(
        const std::string& jsonText,
        AchievementRecord (&outRecords)[kAchievementCount]
    );

    // Deterministic timestamp override for unit tests (0 = use real UTC wall clock).
    void SetClockOverrideForTest(uint64_t unixEpochSec) noexcept;

private:
    uint64_t CurrentUnixSeconds() const noexcept;
    bool SaveLocked() const;

    std::wstring storagePath_;
    mutable std::mutex mutex_;
    AchievementRecord records_[kAchievementCount]{};
    uint64_t clockOverrideSec_ = 0u;
    bool readOnlyPreservation_ = false;
};

// Maximum allowed entries per ID list in `<savePath>.ach.json` (parser fails closed above this limit).
inline constexpr size_t kAchSidecarMaxIdListEntries = 4096u;

// Transient per-mission run state stored alongside retail saves in `<savePath>.ach.json`.
struct AchievementRunSidecar {
    std::string missionLeaf;
    uint64_t saveSize = 0u;
    uint64_t saveMtime = 0u;
    bool tainted = false;
    uint32_t m4DecidedSide = 0u; // 0 = none, 1 = TFR, 2 = Claws
    bool m8aAlarmRaised = false;
    std::vector<uint32_t> playerPlacedMineIds;
    std::vector<uint32_t> nonPlayerMineIds;
    std::vector<uint32_t> defusedMineIds;
    std::vector<uint32_t> hijackCandidateUnitIds;
};

std::string SerializeAchievementSidecarJson(const AchievementRunSidecar& sidecar);
bool ParseAchievementSidecarJson(const std::string& jsonText, AchievementRunSidecar& outSidecar);
bool WriteAchievementSidecarFile(const std::wstring& sidecarPath, const AchievementRunSidecar& sidecar);
bool ReadAchievementSidecarFile(const std::wstring& sidecarPath, AchievementRunSidecar& outSidecar);

// Pure helper checking if a save-file fingerprint matches a loaded sidecar (or fails closed).
bool VerifySidecarFingerprint(
    const AchievementRunSidecar& sidecar,
    uint64_t actualSaveSize,
    uint64_t actualSaveMtime
) noexcept;

// Normalizes a raw mission path (e.g. "Missions\\Campaign\\Mission_4\\Mission_4.mis")
// into a lowercase mission leaf (e.g. "mission_4"), or empty string if invalid.
std::string NormalizeMissionLeaf(const std::string& rawPath);

// Returns true iff the normalized mission leaf is one of the 14 official retail campaign/tutorial maps.
bool IsOfficialCampaignOrTutorialLeaf(const std::string& leaf) noexcept;

// Returns true iff the normalized mission leaf is one of the 13 official campaign maps (excluding tutorial).
bool IsOfficialCampaignLeaf(const std::string& leaf) noexcept;

} // namespace bw
