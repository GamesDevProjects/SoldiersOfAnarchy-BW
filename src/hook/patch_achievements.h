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

// Verified retail struct offsets & diplomacy constants (RU == EN v1.1.2.178).
inline constexpr size_t kAchObjDamageSourceOffset      = 0x6Cu;
inline constexpr size_t kAchMinePlanterObjOffset       = 0x7Cu; // mine + 0x6C + 0x10
inline constexpr size_t kAchMinePlanterPlayerOffset    = 0x80u; // mine + 0x6C + 0x14
inline constexpr size_t kAchUnitCrewListOffset         = 0x430u;
inline constexpr size_t kAchUnitPassListOffset         = 0x43Cu;
inline constexpr size_t kAchAmmoDatasetIdOffset        = 0x08u;
inline constexpr size_t kAchDamageSourceOwnerObjOffset = 0x10u;
inline constexpr size_t kAchDamageSourcePlayerOffset   = 0x14u;
inline constexpr size_t kAchRocketAmmoDatasetOffset    = 0x16Cu;
inline constexpr size_t kAchWeaponDamageSourceOffset   = 0x4Cu;
inline constexpr size_t kAchWeaponAmmoSlotOffset       = 0xF4u;
inline constexpr size_t kAchAmmoSlotDatasetOffset      = 0x30u;
inline constexpr size_t kAchPlayerIdOffset             = 0x20u;
inline constexpr size_t kAchPlayerDiplomacyMapOffset   = 0x90u;
inline constexpr size_t kAchDiplomacyMapHeadOffset     = 0x04u;
inline constexpr size_t kAchDiplomacyNodeKeyOffset     = 0x0Cu;
inline constexpr size_t kAchDiplomacyNodeRelationOffset = 0x10u;

// Verified retail CY2KKIObjectLibrary container offsets (0x5AA570, 0x5AAEE0, 0x5AB6A0, 0x5AB768; RU == EN).
inline constexpr size_t kAchObjLibAllObjectsMapHeadOffset = 0x20u; // std::map<uint32_t, CY2KKIBasicObject*> _Head
inline constexpr size_t kAchObjLibCharsListHeadOffset     = 0x30u; // std::list<CY2KKIChar*> _Head ([node+0x08] = char*)
inline constexpr size_t kAchObjLibDeleteQueueHeadOffset   = 0x60u; // std::list<DeleteEntry> _Head ([node+0x0C] = obj*)
inline constexpr size_t kAchObjLibItemsVecBeginOffset     = 0x6Cu; // std::vector<CY2KKIBasicObject*> (items/mines/C4)
inline constexpr size_t kAchObjLibItemsVecEndOffset       = 0x70u;
inline constexpr size_t kAchObjLibUnitsVecBeginOffset     = 0x88u; // std::vector<CY2KKIUnit*> (classes 0x00 and 0x0D)
inline constexpr size_t kAchObjLibUnitsVecEndOffset       = 0x8Cu;
inline constexpr size_t kAchObjWorldLinkOffset            = 0x178u; // zeroed by 0x575E70 on successful PickUpObject
inline constexpr size_t kAchMineExplodedFlagOffset        = 0x1B8u; // set to 1 by CY2KKIMine::Explode (0x5A7000)

inline constexpr uint32_t kAchDiplomacyRelationNeutral = 0u;
inline constexpr uint32_t kAchDiplomacyRelationEnemy   = 1u;
inline constexpr uint32_t kAchDiplomacyRelationFriend  = 2u;

struct RetailDamageInfoPod {
    uint32_t words[8];
};
static_assert(sizeof(RetailDamageInfoPod) == 32u, "RetailDamageInfoPod must be 32 bytes");

struct AreaSplashCallerSites {
    uintptr_t basicObjDestroyRet = 0u;
    uintptr_t rocketRet1 = 0u;
    uintptr_t rocketRet2 = 0u;
    uintptr_t rocketDirectHitRet = 0u;
    uintptr_t weaponRets[5]{};
};

// Thread-local damage context passed cleanly from weapon/splash/flame/mine/C4 hooks into ApplyDamage.
struct ThreadDamageContext {
    void* sourcePtr = nullptr;
    void* ownerPtr = nullptr;
    void* ownerPlayerPtr = nullptr;
    uint32_t ammoId = 0u;
    uint32_t splashWaveId = 0u;
    bool inFlameCone = false;
    bool inMineOrC4 = false;
    bool suppressDamageSourceFallback = false;
    int depth = 0;
};

enum class MinePickupOutcome : uint8_t {
    PickedUp = 0u,
    FailedStillOnGround = 1u,
    AbortedOrExploded = 2u,
};

struct HostileCrewVehicleSnapshot {
    void* unitPtr = nullptr;
    uint32_t unitObjId = 0u;
};

// Pairs a hand grenade's direct hit (0x5C9586 ApplyWeaponDamage, including CY2KKIUnit* crew-forwarding
// calls into 0x57CB70) with its immediate AreaSplashDmg (0x5C963E, same source = rocket+0x6C and
// excludeObj = victim/unit) into a single #10 kill wave, while never merging separate grenades
// (even if a later projectile reuses the same heap address).
struct GrenadeWaveCoordinator {
    const void* pendingSourcePtr = nullptr;
    const void* pendingDirectVictimPtr = nullptr;
    uint32_t pendingWaveId = 0u;
    bool pendingDirectVictimIsUnit = false;
    bool pendingActive = false;

    uint32_t BeginDirectHit(
        uintptr_t callerRetAddr,
        const AreaSplashCallerSites& sites,
        const void* victim,
        uint32_t victimClass,
        uint32_t ammoId,
        const void* damageSource,
        uint32_t freshWaveId
    ) noexcept;
    uint32_t ResolveAreaSplash(
        uintptr_t callerRetAddr,
        const AreaSplashCallerSites& sites,
        const void* source,
        const void* excludeObj,
        uint32_t resolvedAmmoId,
        uint32_t freshWaveId
    ) noexcept;
    void Reset() noexcept;
};

using DiplomacyLowerBoundFn = const void*(__thiscall*)(const void* mapThis, const uint32_t* keyPtr);

class AchievementTrackerCore;

// Pure binary-layout & attribution helpers (also directly unit-testable).
uint32_t NormalizeSignedFlyTimerMs(int32_t rawTimerMs) noexcept;
const void* SafeResolveScriptCharOwner(const void* scriptElem) noexcept;
bool SafeIsObjectQueuedForDeleteInObjLib(
    const void* objLib,
    const void* targetObj,
    bool& outQueued
) noexcept;
MinePickupOutcome EvaluateMinePickupOutcome(
    const void* objLib,
    const void* mineObj,
    uint32_t mineObjId,
    bool hadWorldLinkBefore,
    bool wasQueuedForDeleteBefore,
    bool wasCharAliveBefore,
    bool isCharDestroyedAfter
) noexcept;
HostileCrewVehicleSnapshot FindIntactHostileVehicleHoldingCharInObjLib(
    const void* objLib,
    const void* ch,
    const void* localPlayer,
    DiplomacyLowerBoundFn lowerBoundFn
) noexcept;
uint32_t FindPlayerCharIdForRpgCharInObjLib(
    const void* objLib,
    const void* rpgChar,
    const void* localPlayer
) noexcept;
bool CheckTigerVisibleToPlayerInObjLib(
    const void* objLib,
    const void* localPlayer
) noexcept;
bool IsPlayerHostileToLocalPlayerWithLookup(
    const void* targetPlayer,
    const void* localPlayer,
    DiplomacyLowerBoundFn lowerBoundFn
) noexcept;
bool IsPartyObjectHostileToPlayerWithLookup(
    const void* obj,
    const void* localPlayer,
    DiplomacyLowerBoundFn lowerBoundFn
) noexcept;
bool IsExplosivePlantedByPlayer(const void* obj, const void* localPlayer) noexcept;
bool IsMineOwnedByPlayerForDisarm(
    const void* mineObj,
    uint32_t mineObjId,
    const void* localPlayer,
    const AchievementTrackerCore* tracker
) noexcept;
const void* ExtractDamageInfoSourcePtr(const RetailDamageInfoPod& dmg) noexcept;
void ResolveEffectiveDamageAttacker(
    const ThreadDamageContext& ctx,
    const RetailDamageInfoPod& dmg,
    const void*& outAttackerObj,
    const void*& outAttackerPlayer
) noexcept;
ThreadDamageContext BuildWeaponDamageContext(
    const void* ammoDataset,
    const void* damageSource
) noexcept;
ThreadDamageContext BuildExplosiveDetonationContext(
    void* explosiveObj,
    bool isTrackedNonPlayerMine = false
) noexcept;
ThreadDamageContext BuildAreaSplashDamageContext(
    uintptr_t callerRetAddr,
    const AreaSplashCallerSites& sites,
    void* source,
    void* excludeObj,
    uint32_t splashWaveId,
    bool isTrackedNonPlayerMine = false
) noexcept;
ThreadDamageContext GetCurrentThreadDamageContext() noexcept;
bool ShouldRecordMissionExtro(
    const void* missionContext,
    long origHr,
    uint32_t extroNumber
) noexcept;

// RAII guard replacing thread-local damage context with a clean nested frame (zero field bleed).
class ScopedThreadDamageContext {
public:
    explicit ScopedThreadDamageContext(const ThreadDamageContext& next) noexcept;
    ~ScopedThreadDamageContext() noexcept;

    ScopedThreadDamageContext(const ScopedThreadDamageContext&) = delete;
    ScopedThreadDamageContext& operator=(const ScopedThreadDamageContext&) = delete;

private:
    ThreadDamageContext prev_{};
};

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

    // Cheat tainting & anti-cheat hook integrity
    void SetAntiCheatHooksInstalled(bool installed) noexcept;
    bool AreAntiCheatHooksInstalled() const noexcept;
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
    void OnPlayerUnitThrewSmoke(uint32_t unitObjectId, uint64_t nowMs, bool isSafeSp = true);
    void OnPlayerMinePlaced(uint32_t mineObjectId);
    void OnNonPlayerMineTouchedByFailedPickup(uint32_t mineObjectId);
    bool IsPlayerPlacedMine(uint32_t mineObjectId) const noexcept;
    bool IsNonPlayerMine(uint32_t mineObjectId) const noexcept;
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
    bool antiCheatHooksInstalled_ = true;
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
    std::unordered_set<uint32_t> nonPlayerMineIds_;
    std::unordered_set<uint32_t> defusedMineIds_;
    std::unordered_set<uint32_t> hijackCandidateUnitIds_;
};

// Installs / uninstalls the SoA achievements runtime module in version.dll.
// UninstallAchievementsPatch returns false if an in-flight hook did not drain before timeout
// (caller must skip MH_Uninitialize() to avoid freeing active trampolines during process exit).
bool InstallAchievementsPatch(const Config& cfg);
bool UninstallAchievementsPatch();

} // namespace bw
