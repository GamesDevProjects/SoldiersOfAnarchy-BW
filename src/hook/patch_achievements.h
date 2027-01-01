#pragma once

#include "common/bw_achievements.h"
#include "common/bw_config.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace bw {

// Verified retail object / ammo / unit constants (re/notes/stage_achievements_findings.md).
inline constexpr uint32_t kAchObjClassUnit     = 0u;
inline constexpr uint32_t kAchObjClassBuild    = 1u;
inline constexpr uint32_t kAchObjClassVeget    = 2u;
inline constexpr uint32_t kAchObjClassAnim     = 3u;
inline constexpr uint32_t kAchObjClassChar     = 4u;
inline constexpr uint32_t kAchObjClassMine     = 0x0Au;
inline constexpr uint32_t kAchObjClassTimeBomb = 0x0Cu;
inline constexpr uint32_t kAchObjClassAirUnit  = 0x0Du;

inline constexpr uint32_t kAchOlbUnitHummer = 0u;
inline constexpr uint32_t kAchOlbUnitBm21   = 5u;
inline constexpr uint32_t kAchOlbUnitHind   = 8u;
inline constexpr uint32_t kAchOlbUnitHip    = 9u;
inline constexpr uint32_t kAchOlbUnitMd500  = 11u;
inline constexpr uint32_t kAchOlbUnitOh58   = 12u;
inline constexpr uint32_t kAchOlbBuildKirche = 162u;
inline constexpr uint32_t kAchOlbAnimTiger   = 4001u;

inline constexpr uint32_t kAchAmmoCrossbow   = 24u;
inline constexpr uint32_t kAchAmmoFlamer     = 69u;
inline constexpr uint32_t kAchAmmoKnife      = 133u;
inline constexpr uint32_t kAchAmmoGrenade    = 134u;
inline constexpr uint32_t kAchAmmoMolotov    = 135u;
inline constexpr uint32_t kAchAmmoDragunov   = 142u;

inline constexpr uint32_t kAchWallClimbWindowMs   = 30000u;
inline constexpr uint32_t kAchSmokeUnderFireMs    = 10000u;
inline constexpr uint32_t kAchSpotterGraceMs      = 8000u;
inline constexpr float    kAchSpotterMinRange     = 45.0f;

// Pure console command cheat classifiers (verified against 0x85CF10 & 0x846DB8 tables).
bool IsMissionConsoleCheatCommand(uint32_t cmdId) noexcept;
bool IsBunkerConsoleCheatCommand(uint32_t cmdId) noexcept;

// Pure unit/olb classification helpers.
bool IsHelicopterOlbId(uint32_t olbId) noexcept;
bool IsArmoredVehicleOlbId(uint32_t olbId) noexcept;

// Pure combat kill event fed into AchievementTrackerCore (also directly unit-testable).
struct AchievementKillEvent {
    uint64_t nowMs = 0u;
    uint32_t victimClassType = 0u;
    uint32_t victimOlbId = 0u;
    uint32_t victimObjectId = 0u;
    bool victimIsHostile = false;
    bool attackerIsPlayer = false;
    uint32_t attackerObjectId = 0u;
    uint32_t attackerFlyTimerMs = 0u;
    uint32_t ammoId = 0u;
    uint32_t splashWaveId = 0u; // non-zero when triggered inside a single AreaSplashDmg call
    bool viaFlameCone = false;
    bool viaPlayerMineOrC4 = false;
    float distance = 0.0f;
};

using AchievementToastNotifyFn = std::function<void(AchievementId id)>;

// Pure, thread-safe achievement tracking state machine covering all 24 achievements,
// cheat-taint isolation, and save/load sidecar state.
class AchievementTrackerCore {
public:
    explicit AchievementTrackerCore(
        IAchievementBackend* backend,
        AchievementToastNotifyFn toastNotify = nullptr
    );

    void SetToastNotify(AchievementToastNotifyFn toastNotify);

    // Session & mission lifecycle
    void OnMissionStartedFresh(const std::string& missionLeaf);
    void OnMissionLoadedFromSave(
        const std::string& fallbackMissionLeaf,
        const AchievementRunSidecar* sidecar,
        bool sidecarTampered = false
    );
    void OnMissionEnded();
    AchievementRunSidecar BuildSidecarSnapshot(uint64_t saveSize, uint64_t saveMtime) const;

    // Cheat tainting
    void OnMissionConsoleCommand(uint32_t cmdId);
    void OnBunkerConsoleCommand(uint32_t cmdId);
    bool IsRunTainted() const noexcept;
    bool IsBunkerTainted() const noexcept;
    std::string ActiveMissionLeaf() const;

    // Mechanics events
    void OnPlayerCharClimbed(uint32_t charObjectId, uint64_t nowMs);
    void OnPlayerCharUsedFly(uint32_t charObjectId, uint32_t prevFlyTimerMs);
    void OnPlayerCharFernglasStart(uint32_t charObjectId, uint64_t nowMs);
    void OnPlayerCharFernglasEnd(uint32_t charObjectId, uint64_t nowMs);
    void OnPlayerUnitDamagedByEnemy(uint32_t unitObjectId, uint64_t nowMs);
    void OnPlayerUnitThrewSmoke(uint32_t unitObjectId, uint64_t nowMs);
    void OnPlayerMinePlaced(uint32_t mineObjectId);
    void OnPlayerCharDisarmedMine(uint32_t mineObjectId, bool isSafeSp);
    void OnEnemyVehicleCrewEliminatedIntact(uint32_t unitObjectId);
    void OnUnitOwnershipTransferredToPlayer(uint32_t unitObjectId, uint32_t unitOlbId, bool wasPlayerOwned, bool isSafeSp);
    void OnKillEvent(const AchievementKillEvent& evt, bool isSafeSp);

    // Campaign / Script / Dialog events
    void OnDialogStarted(const std::string& dialogName, bool isSafeSp);
    void OnMissionStateExecuted(uint32_t stateCode, bool isSafeSp);
    void OnMissionExtroExecuted(uint32_t extroNumber, bool isSafeSp);
    void OnTigerSpottedByPlayer(bool isSafeSp);

private:
    bool CanAwardGeneral(bool isSafeSp) const noexcept;
    bool CanAwardInMission(bool isSafeSp, const char* requiredLeaf) const noexcept;
    void TryUnlock(AchievementId id);
    void TryAddProgress(AchievementId id, uint32_t delta);
    void TrySetBit(AchievementId id, uint32_t bitIndex);

    IAchievementBackend* backend_ = nullptr;
    AchievementToastNotifyFn toastNotify_;

    mutable std::mutex mutex_;
    std::string activeMissionLeaf_;
    bool runTainted_ = false;
    bool bunkerTainted_ = false;
    uint32_t m4DecidedSide_ = 0u; // 0 = none, 1 = TFR, 2 = Claws
    bool m8aAlarmRaised_ = false;

    std::unordered_map<uint32_t, uint64_t> charLastClimbMs_;
    std::unordered_map<uint32_t, uint32_t> charFlyKills_;
    std::unordered_map<uint32_t, uint32_t> charLastFlyTimerMs_;
    std::unordered_map<uint32_t, uint64_t> unitLastEnemyHitMs_;
    std::unordered_set<uint32_t> activeFernglasChars_;
    uint64_t lastFernglasEndMs_ = 0u;

    uint32_t lastGrenadeWaveId_ = 0u;
    std::unordered_set<uint32_t> grenadeWaveVictims_;

    std::unordered_set<uint32_t> playerPlacedMineIds_;
    std::unordered_set<uint32_t> defusedMineIds_;
    std::unordered_set<uint32_t> hijackCandidateUnitIds_;
};

// Installs / uninstalls the SoA achievements runtime module in version.dll.
// UninstallAchievementsPatch returns false if an in-flight hook did not drain before timeout
// (caller must skip MH_Uninitialize() to avoid freeing active trampolines during process exit).
bool InstallAchievementsPatch(const Config& cfg);
bool UninstallAchievementsPatch();

} // namespace bw
