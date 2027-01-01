#include "hook/patch_achievements.h"

#include "common/bw_aob.h"
#include "common/bw_dx7_bridge_abi.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_build_info.h"
#include "hook/bw_game_state.h"
#include "hook/bw_runtime.h"
#include "hook/patch_blast_cutout.h"
#include "hook/patch_loot_highlight.h"
#include "hook/patch_render_pass.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bw {

// ---------------------------------------------------------------------------
// Pure Classifiers & State Machine (Unit-Tested Directly)
// ---------------------------------------------------------------------------

bool IsMissionConsoleCheatCommand(uint32_t cmdId) noexcept {
    // Retail mission console table (VA 0x85CF10, cases 0..12):
    //   0=quitter, 6=kick, 7=kickn, 8=playerlist, 9=nick, 10=sfxon, 11=sfxoff, 12=sfxdebug -> benign
    //   1=hittingandhealing, 2=endlessmunition, 3=immortalone, 4=winmission, 5=speedhack -> cheats
    return cmdId >= 1u && cmdId <= 5u;
}

bool IsBunkerConsoleCheatCommand(uint32_t cmdId) noexcept {
    // Retail bunker console table (VA 0x846DB8, cases 0..14):
    //   0=quitter, 3=getsetting -> benign
    //   1=soldierspawn, 2=showtrader, 4=equipment, 5=vehicle, 6=mission,
    //   7..13=dev QA presets (ronny..sebastian), 14=allvehicles -> cheats
    return cmdId != 0u && cmdId != 3u && cmdId <= 14u;
}

bool IsHelicopterOlbId(uint32_t olbId) noexcept {
    return olbId == kAchOlbUnitHind ||
           olbId == kAchOlbUnitHip ||
           olbId == kAchOlbUnitMd500 ||
           olbId == kAchOlbUnitOh58;
}

bool IsArmoredVehicleOlbId(uint32_t olbId) noexcept {
    switch (olbId) {
        case 3u:  // UNIT_2S3
        case 4u:  // UNIT_BTR80
        case 5u:  // UNIT_BM21
        case 6u:  // UNIT_BMP1
        case 7u:  // UNIT_BULL
        case 13u: // UNIT_T80
        case 14u: // UNIT_T55
        case 15u: // UNIT_SHILKA
        case 16u: // UNIT_M1A1
        case 17u: // UNIT_VULCAN
            return true;
        default:
            return false;
    }
}

namespace {

std::string ToLowerAscii(const std::string& in) {
    std::string out = in;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

} // namespace

AchievementTrackerCore::AchievementTrackerCore(
    IAchievementBackend* backend,
    AchievementToastNotifyFn toastNotify
)
    : backend_(backend),
      toastNotify_(std::move(toastNotify)) {}

void AchievementTrackerCore::SetToastNotify(AchievementToastNotifyFn toastNotify) {
    std::lock_guard<std::mutex> lock(mutex_);
    toastNotify_ = std::move(toastNotify);
}

void AchievementTrackerCore::OnMissionStartedFresh(const std::string& missionLeaf) {
    std::lock_guard<std::mutex> lock(mutex_);
    activeMissionLeaf_ = NormalizeMissionLeaf(missionLeaf);
    runTainted_ = bunkerTainted_;
    bunkerTainted_ = false;
    m4DecidedSide_ = 0u;
    m8aAlarmRaised_ = false;
    charLastClimbMs_.clear();
    charFlyKills_.clear();
    charLastFlyTimerMs_.clear();
    unitLastEnemyHitMs_.clear();
    activeFernglasChars_.clear();
    lastFernglasEndMs_ = 0u;
    lastGrenadeWaveId_ = 0u;
    grenadeWaveVictims_.clear();
    playerPlacedMineIds_.clear();
    defusedMineIds_.clear();
    hijackCandidateUnitIds_.clear();
}

void AchievementTrackerCore::OnMissionLoadedFromSave(
    const std::string& fallbackMissionLeaf,
    const AchievementRunSidecar* sidecar,
    bool sidecarTampered
) {
    std::lock_guard<std::mutex> lock(mutex_);
    charLastClimbMs_.clear();
    charFlyKills_.clear();
    charLastFlyTimerMs_.clear();
    unitLastEnemyHitMs_.clear();
    activeFernglasChars_.clear();
    lastFernglasEndMs_ = 0u;
    lastGrenadeWaveId_ = 0u;
    grenadeWaveVictims_.clear();
    playerPlacedMineIds_.clear();
    defusedMineIds_.clear();
    hijackCandidateUnitIds_.clear();

    if (sidecar != nullptr && !sidecarTampered) {
        activeMissionLeaf_ = !sidecar->missionLeaf.empty()
            ? NormalizeMissionLeaf(sidecar->missionLeaf)
            : NormalizeMissionLeaf(fallbackMissionLeaf);
        runTainted_ = sidecar->tainted;
        m4DecidedSide_ = sidecar->m4DecidedSide;
        m8aAlarmRaised_ = sidecar->m8aAlarmRaised;
        for (uint32_t id : sidecar->defusedMineIds) {
            defusedMineIds_.insert(id);
        }
        for (uint32_t id : sidecar->hijackCandidateUnitIds) {
            hijackCandidateUnitIds_.insert(id);
        }
    } else {
        // Fail-closed: missing, deleted, corrupt, or mismatched sidecar cannot prove an untainted run
        // (prevents deleting `.ach.json` and restarting to launder cheats, and never carries stale mission leaf).
        activeMissionLeaf_ = NormalizeMissionLeaf(fallbackMissionLeaf);
        runTainted_ = true;
        m4DecidedSide_ = 0u;
        m8aAlarmRaised_ = true;
    }
}

void AchievementTrackerCore::OnMissionEnded() {
    std::lock_guard<std::mutex> lock(mutex_);
    charLastClimbMs_.clear();
    charFlyKills_.clear();
    charLastFlyTimerMs_.clear();
    unitLastEnemyHitMs_.clear();
    activeFernglasChars_.clear();
    lastFernglasEndMs_ = 0u;
    lastGrenadeWaveId_ = 0u;
    grenadeWaveVictims_.clear();
    playerPlacedMineIds_.clear();
}

AchievementRunSidecar AchievementTrackerCore::BuildSidecarSnapshot(
    uint64_t saveSize,
    uint64_t saveMtime
) const {
    std::lock_guard<std::mutex> lock(mutex_);
    AchievementRunSidecar sc{};
    sc.missionLeaf = activeMissionLeaf_;
    sc.saveSize = saveSize;
    sc.saveMtime = saveMtime;
    sc.tainted = runTainted_;
    sc.m4DecidedSide = m4DecidedSide_;
    sc.m8aAlarmRaised = m8aAlarmRaised_;
    sc.defusedMineIds.assign(defusedMineIds_.begin(), defusedMineIds_.end());
    std::sort(sc.defusedMineIds.begin(), sc.defusedMineIds.end());
    sc.hijackCandidateUnitIds.assign(hijackCandidateUnitIds_.begin(), hijackCandidateUnitIds_.end());
    std::sort(sc.hijackCandidateUnitIds.begin(), sc.hijackCandidateUnitIds.end());
    return sc;
}

void AchievementTrackerCore::OnMissionConsoleCommand(uint32_t cmdId) {
    if (!IsMissionConsoleCheatCommand(cmdId)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!runTainted_) {
        runTainted_ = true;
        BW_LOG_INFO("Achievements: mission run tainted by console cheat cmd=%u.", cmdId);
    }
}

void AchievementTrackerCore::OnBunkerConsoleCommand(uint32_t cmdId) {
    if (!IsBunkerConsoleCheatCommand(cmdId)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!bunkerTainted_) {
        bunkerTainted_ = true;
        BW_LOG_INFO("Achievements: bunker session tainted by console cheat cmd=%u.", cmdId);
    }
}

bool AchievementTrackerCore::IsRunTainted() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return runTainted_;
}

bool AchievementTrackerCore::IsBunkerTainted() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return bunkerTainted_;
}

std::string AchievementTrackerCore::ActiveMissionLeaf() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return activeMissionLeaf_;
}

bool AchievementTrackerCore::CanAwardGeneral(bool isSafeSp) const noexcept {
    return backend_ != nullptr && isSafeSp && !runTainted_;
}

bool AchievementTrackerCore::CanAwardInMission(bool isSafeSp, const char* requiredLeaf) const noexcept {
    if (!CanAwardGeneral(isSafeSp)) {
        return false;
    }
    if (!requiredLeaf || requiredLeaf[0] == '\0') {
        return true;
    }
    return activeMissionLeaf_ == requiredLeaf;
}

void AchievementTrackerCore::TryUnlock(AchievementId id) {
    if (!backend_) {
        return;
    }
    if (backend_->Unlock(id)) {
        if (const AchievementDef* def = GetAchievementDef(id)) {
            BW_LOG_INFO("Achievements: UNLOCKED %s (%s)", def->apiName, def->titleEn);
        }
        if (toastNotify_) {
            toastNotify_(id);
        }
    }
}

void AchievementTrackerCore::TryAddProgress(AchievementId id, uint32_t delta) {
    if (!backend_) {
        return;
    }
    if (backend_->AddProgress(id, delta)) {
        if (const AchievementDef* def = GetAchievementDef(id)) {
            BW_LOG_INFO("Achievements: UNLOCKED %s (%s)", def->apiName, def->titleEn);
        }
        if (toastNotify_) {
            toastNotify_(id);
        }
    }
}

void AchievementTrackerCore::TrySetBit(AchievementId id, uint32_t bitIndex) {
    if (!backend_) {
        return;
    }
    if (backend_->SetBitmaskBit(id, bitIndex)) {
        if (const AchievementDef* def = GetAchievementDef(id)) {
            BW_LOG_INFO("Achievements: UNLOCKED %s (%s)", def->apiName, def->titleEn);
        }
        if (toastNotify_) {
            toastNotify_(id);
        }
    }
}

void AchievementTrackerCore::OnPlayerCharClimbed(uint32_t charObjectId, uint64_t nowMs) {
    if (charObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    charLastClimbMs_[charObjectId] = nowMs;
}

void AchievementTrackerCore::OnPlayerCharUsedFly(uint32_t charObjectId, uint32_t /*prevFlyTimerMs*/) {
    if (charObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    // Every Fly dose starts a fresh 3-kill streak (even when popped while a prior dose is still active).
    charFlyKills_[charObjectId] = 0u;
    charLastFlyTimerMs_.erase(charObjectId);
}

void AchievementTrackerCore::OnPlayerCharFernglasStart(uint32_t charObjectId, uint64_t /*nowMs*/) {
    if (charObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    activeFernglasChars_.insert(charObjectId);
}

void AchievementTrackerCore::OnPlayerCharFernglasEnd(uint32_t charObjectId, uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    activeFernglasChars_.erase(charObjectId);
    lastFernglasEndMs_ = nowMs;
}

void AchievementTrackerCore::OnPlayerUnitDamagedByEnemy(uint32_t unitObjectId, uint64_t nowMs) {
    if (unitObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    unitLastEnemyHitMs_[unitObjectId] = nowMs;
}

void AchievementTrackerCore::OnPlayerUnitThrewSmoke(uint32_t unitObjectId, uint64_t nowMs) {
    if (unitObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!CanAwardGeneral(true)) {
        return;
    }
    const auto it = unitLastEnemyHitMs_.find(unitObjectId);
    if (it != unitLastEnemyHitMs_.end() && nowMs >= it->second &&
        (nowMs - it->second) <= kAchSmokeUnderFireMs) {
        TryUnlock(AchievementId::MechSmokeScreen);
    }
}

void AchievementTrackerCore::OnPlayerMinePlaced(uint32_t mineObjectId) {
    if (mineObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    playerPlacedMineIds_.insert(mineObjectId);
}

void AchievementTrackerCore::OnPlayerCharDisarmedMine(uint32_t mineObjectId, bool isSafeSp) {
    if (mineObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!CanAwardGeneral(isSafeSp)) {
        return;
    }
    if (activeMissionLeaf_ == "tutorial") {
        return;
    }
    if (playerPlacedMineIds_.count(mineObjectId) != 0u) {
        return;
    }
    if (!defusedMineIds_.insert(mineObjectId).second) {
        return;
    }
    TryAddProgress(AchievementId::MechDefusalExpert, 1u);
}

void AchievementTrackerCore::OnEnemyVehicleCrewEliminatedIntact(uint32_t unitObjectId) {
    if (unitObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    hijackCandidateUnitIds_.insert(unitObjectId);
}

void AchievementTrackerCore::OnUnitOwnershipTransferredToPlayer(
    uint32_t unitObjectId,
    uint32_t unitOlbId,
    bool wasPlayerOwned,
    bool isSafeSp
) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (wasPlayerOwned || !CanAwardGeneral(isSafeSp)) {
        return;
    }

    // #11 Everybody Out!: captured an enemy vehicle whose crew was killed intact by player
    if (unitObjectId != 0u && hijackCandidateUnitIds_.erase(unitObjectId) > 0u) {
        TryUnlock(AchievementId::MechCleanHijack);
    }

    // #17 Gone in 60 Seconds (Mission 7): claim the timed-escape BM-21 Grad
    if (activeMissionLeaf_ == "mission_7" && unitOlbId == kAchOlbUnitBm21) {
        TryUnlock(AchievementId::MissM7Bm21Snatch);
    }
}

void AchievementTrackerCore::OnKillEvent(const AchievementKillEvent& evt, bool isSafeSp) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!CanAwardGeneral(isSafeSp) || !evt.attackerIsPlayer) {
        return;
    }

    // #25 Unshakeable Faith: destroy the 2,300-armor village church (kirche, olbId 162)
    if (evt.victimClassType == kAchObjClassBuild && evt.victimOlbId == kAchOlbBuildKirche) {
        TryUnlock(AchievementId::JokeToughChurch);
        return;
    }

    if (!evt.victimIsHostile) {
        return;
    }

    const bool isHostileChar = (evt.victimClassType == kAchObjClassChar);
    const bool isHostileUnit =
        (evt.victimClassType == kAchObjClassUnit || evt.victimClassType == kAchObjClassAirUnit);
    const bool isHostileCombatant = isHostileChar || isHostileUnit;

    // #1 No-Fly Zone: bring down an enemy helicopter with any weapon
    if (isHostileUnit && IsHelicopterOlbId(evt.victimOlbId)) {
        TryUnlock(AchievementId::MechNoFlyZone);
    }

    // #2 Silent Approach: hostile soldier killed with Throwing Knife (133) or Crossbow (24)
    if (isHostileChar && (evt.ammoId == kAchAmmoKnife || evt.ammoId == kAchAmmoCrossbow)) {
        TryUnlock(AchievementId::MechSilentBlade);
    }

    // #3 Over the Fence: player soldier climbed a wall/gate and killed a hostile within 30s
    if (isHostileCombatant && evt.attackerObjectId != 0u) {
        const auto it = charLastClimbMs_.find(evt.attackerObjectId);
        if (it != charLastClimbMs_.end() && evt.nowMs >= it->second &&
            (evt.nowMs - it->second) <= kAchWallClimbWindowMs) {
            TryUnlock(AchievementId::MechWallClimber);
        }
    }

    // #4 Road Gift: hostile armored vehicle destroyed by player-placed mine or C4 (outside Tutorial)
    if (isHostileUnit &&
        activeMissionLeaf_ != "tutorial" &&
        evt.viaPlayerMineOrC4 &&
        IsArmoredVehicleOlbId(evt.victimOlbId)) {
        TryUnlock(AchievementId::MechSapperTrap);
    }

    // #7 Witness Me!: >= 3 hostile kills by a single soldier within a single Fly stimulant dose
    if (isHostileCombatant && evt.attackerObjectId != 0u) {
        if (evt.attackerFlyTimerMs > 0u) {
            const auto prevIt = charLastFlyTimerMs_.find(evt.attackerObjectId);
            if (prevIt != charLastFlyTimerMs_.end() && evt.attackerFlyTimerMs > prevIt->second) {
                // Fly timer jumped upward -> new stimulant dose started; reset kill streak.
                charFlyKills_[evt.attackerObjectId] = 0u;
            }
            charLastFlyTimerMs_[evt.attackerObjectId] = evt.attackerFlyTimerMs;
            uint32_t& kills = charFlyKills_[evt.attackerObjectId];
            ++kills;
            if (kills >= 3u) {
                TryUnlock(AchievementId::MechFlyHigh);
            }
        } else {
            charFlyKills_.erase(evt.attackerObjectId);
            charLastFlyTimerMs_.erase(evt.attackerObjectId);
        }
    }

    // #8 Playing with Fire: hostile unit killed by Molotov (135) or Flamethrower (69 / FlameCone)
    if (isHostileCombatant &&
        (evt.ammoId == kAchAmmoMolotov || evt.ammoId == kAchAmmoFlamer || evt.viaFlameCone)) {
        TryUnlock(AchievementId::MechFireStarter);
    }

    // #9 Eyes on Target: hostile killed by Dragunov SVD (142) from long range while binoculars active/recent
    if (isHostileCombatant && evt.ammoId == kAchAmmoDragunov && evt.distance >= kAchSpotterMinRange) {
        const bool spotterActive =
            !activeFernglasChars_.empty() ||
            (lastFernglasEndMs_ != 0u && evt.nowMs >= lastFernglasEndMs_ &&
             (evt.nowMs - lastFernglasEndMs_) <= kAchSpotterGraceMs);
        if (spotterActive) {
            TryUnlock(AchievementId::MechSpotterSniper);
        }
    }

    // #10 Clean Sweep: >= 3 distinct hostile units killed by a single hand grenade (134)
    if (isHostileCombatant && evt.ammoId == kAchAmmoGrenade && evt.splashWaveId != 0u && evt.victimObjectId != 0u) {
        if (evt.splashWaveId != lastGrenadeWaveId_) {
            lastGrenadeWaveId_ = evt.splashWaveId;
            grenadeWaveVictims_.clear();
        }
        grenadeWaveVictims_.insert(evt.victimObjectId);
        if (grenadeWaveVictims_.size() >= 3u) {
            TryUnlock(AchievementId::MechGrenadeStrike);
        }
    }
}

void AchievementTrackerCore::OnDialogStarted(const std::string& dialogName, bool isSafeSp) {
    if (dialogName.empty()) {
        return;
    }
    const std::string lower = ToLowerAscii(dialogName);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!CanAwardGeneral(isSafeSp)) {
        return;
    }

    // Tutorial gags
    if (activeMissionLeaf_ == "tutorial") {
        if (lower == "playerattackshimselfdial") {
            TryUnlock(AchievementId::JokeTutFriendlyFire);
        } else if (lower == "getout_dialog") {
            TryUnlock(AchievementId::JokeTutImpatientPilot);
        }
        return;
    }

    // Mission 1
    if (activeMissionLeaf_ == "mission_1") {
        if (lower == "graveyard_dialog") {
            TrySetBit(AchievementId::MissGhostsAndDemons, 0u);
        } else if (lower == "hillbilly_dialog") {
            TryUnlock(AchievementId::MissM1Hermit);
        } else if (lower == "walking_dialog") {
            TryUnlock(AchievementId::JokeM1EnjoyTheWalk);
        }
        return;
    }

    // Mission 2
    if (activeMissionLeaf_ == "mission_2") {
        if (lower == "lunatic_dialog") {
            TrySetBit(AchievementId::MissGhostsAndDemons, 1u);
        }
        return;
    }

    // Mission 3
    if (activeMissionLeaf_ == "mission_3") {
        // Easteregg -> The ContainerCar is mine ("hummer found" dialog, distinct from hostile Hummers)
        if (lower == "hummer found") {
            TryUnlock(AchievementId::MissM3ContainerCar);
        }
        return;
    }

    // Mission 4
    if (activeMissionLeaf_ == "mission_4") {
        if (lower == "preacher_dialog") {
            TrySetBit(AchievementId::MissGhostsAndDemons, 2u);
        } else if (lower == "tfr_boss_dialog" || lower == "tfr_phase_one_dialog") {
            m4DecidedSide_ = 1u;
        } else if (lower == "claw_boss_dialog" || lower == "claws_phase_one_dialog" || lower == "claw_phase_one_dialog") {
            m4DecidedSide_ = 2u;
        } else if (lower == "tfr_win_dialog") {
            m4DecidedSide_ = 1u;
            TrySetBit(AchievementId::MissM4BothSides, 0u);
        } else if (lower == "claw_win_dialog") {
            m4DecidedSide_ = 2u;
            TrySetBit(AchievementId::MissM4BothSides, 1u);
        }
        return;
    }

    // Mission 7
    if (activeMissionLeaf_ == "mission_7") {
        if (lower == "self_destruct_dialog") {
            TryUnlock(AchievementId::JokeM7BeepingNoise);
        }
        return;
    }

    // Mission 8A
    if (activeMissionLeaf_ == "mission_8a") {
        if (lower == "globalalarmdial") {
            m8aAlarmRaised_ = true;
        } else if (lower == "missiondial_1" && !m8aAlarmRaised_) {
            TryUnlock(AchievementId::MissM8aPerfectCover);
        }
        return;
    }
}

void AchievementTrackerCore::OnMissionStateExecuted(uint32_t stateCode, bool isSafeSp) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!CanAwardGeneral(isSafeSp)) {
        return;
    }
    // stateCode == 0 is Mission Won in CY2KKIEvent_MissionState::Execute (0x593380).
    if (stateCode == 0u && activeMissionLeaf_ == "mission_4") {
        if (m4DecidedSide_ == 1u) {
            TrySetBit(AchievementId::MissM4BothSides, 0u);
        } else if (m4DecidedSide_ == 2u) {
            TrySetBit(AchievementId::MissM4BothSides, 1u);
        }
    }
}

void AchievementTrackerCore::OnMissionExtroExecuted(uint32_t extroNumber, bool isSafeSp) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!CanAwardGeneral(isSafeSp)) {
        return;
    }
    // extroNumber: 1 = STORY_EXTRO_A (M9a), 2 = STORY_EXTRO_B1 (M9b), 3 = STORY_EXTRO_B2 (M9b)
    const bool validCampaignFinale =
        (extroNumber == 1u && activeMissionLeaf_ == "mission_9a") ||
        ((extroNumber == 2u || extroNumber == 3u) && activeMissionLeaf_ == "mission_9b");
    if (validCampaignFinale) {
        TrySetBit(AchievementId::MissAllEndings, extroNumber - 1u);
    }
}

void AchievementTrackerCore::OnTigerSpottedByPlayer(bool isSafeSp) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (CanAwardInMission(isSafeSp, "mission_7")) {
        TryUnlock(AchievementId::MissM7LastTiger);
    }
}

// ---------------------------------------------------------------------------
// Retail Engine Hook Integration (version.dll)
// ---------------------------------------------------------------------------

namespace {

// Verified retail struct offsets (re/notes/stage_achievements_findings.md, RU == EN v1.1.2.178).
constexpr size_t kObjOlbIdOffset          = 0x04u;
constexpr size_t kObjClassTypeOffset      = 0x08u;
constexpr size_t kObjIdOffset             = 0x10u;
constexpr size_t kObjPosXOffset           = 0x54u;
constexpr size_t kObjPosYOffset           = 0x58u;
constexpr size_t kObjPosZOffset           = 0x5Cu;
constexpr size_t kObjPartyPlayerOffset    = 0x198u;
constexpr size_t kCharRpgOffset           = 0x320u;
constexpr size_t kCharRpgFlyTimerOffset   = 0x40u;
constexpr size_t kCharRpgSkill0Offset     = 0x58u;
constexpr size_t kCharRpgSkill1Offset     = 0x5Cu;
constexpr uint32_t kRpgSkillDemolition    = 1u;
constexpr size_t kCharAliveFlagOffset     = 0x324u;
constexpr size_t kUnitCrewListOffset      = 0x438u;
constexpr size_t kUnitPassListOffset      = 0x43Cu;
constexpr size_t kAmmoSourceOwnerOffset   = 0x10u;
constexpr size_t kAmmoSourceIdOffset      = 0x14u;
constexpr size_t kDialogLibActiveIdxOff   = 0x04u;
constexpr size_t kDialogLibVecBeginOff    = 0x10u;
constexpr size_t kDialogLibVecEndOff      = 0x14u;
constexpr size_t kDialogEntryStride       = 0x44u;
constexpr size_t kDialogEntryNameOff      = 0x04u;
constexpr size_t kEventExtroNumberOff     = 0x20u;
constexpr size_t kEventMissionStateOff    = 0x20u;
constexpr size_t kVfuncIsDestroyedSlot    = 0x1A0u / sizeof(void*);
constexpr uint32_t kTigerPollIntervalMs   = 500u;

struct RetailDamageInfoPod {
    uint32_t words[8];
};
static_assert(sizeof(RetailDamageInfoPod) == 32u, "RetailDamageInfoPod must be 32 bytes");

using ApplyDamageFn = void(__thiscall*)(void* self, RetailDamageInfoPod dmg);
using ApplyWeaponDamageFn = void(__thiscall*)(void* self, void* ammoSource, float dist);
using FlameConeDmgFn = void(__cdecl*)(
    void* p0, void* p1, void* p2, float f3, float f4, float f5, float f6, void* p7, void* p8
);
using AreaSplashDmgFn = void(__cdecl*)(
    float x, float y, float z, float radius,
    float charHp, float objHp, float armDmg, float pen,
    void* source, uint32_t flags
);
using DialogStartFn = HRESULT(__thiscall*)(void* dialogLib, uint32_t dialogId);
using SetMissionExtroFn = HRESULT(__thiscall*)(void* eventObj);
using MissionStateExecFn = HRESULT(__thiscall*)(void* eventObj);
using MissionConsoleDispatchFn = void(__thiscall*)(void* mission, uint32_t cmdId, Msvc6StringByVal argStr);
using BunkerConsoleDispatchFn = uint8_t(__thiscall*)(void* bunker, uint32_t cmdId, Msvc6StringByVal argStr);
using UnitSetPlayerFn = void(__thiscall*)(void* unit, void* newPlayer);
using UnitThrowSmokeFn = void(__thiscall*)(void* unit, uint32_t arg1, uint32_t arg2);
using CharScriptVoidFn = void(__thiscall*)(void* scriptElem);
using CharPickUpObjectFn = void(__thiscall*)(void* ch, void* obj);
using RpgCharUseItemFn = void(__thiscall*)(void* rpgChar, uint32_t itemType);
using TimeBombExplodeFn = void(__thiscall*)(void* timeBomb);

std::atomic<bool> g_installed{false};
std::atomic<int32_t> g_inFlightCallbacks{0};
std::atomic<uintptr_t> g_objectLibrarySlotAddr{0u};
std::atomic<uintptr_t> g_playerLibrarySlotAddr{0u};
std::atomic<uint64_t> g_lastTigerPollMs{0u};
std::atomic<uint32_t> g_nextSplashWaveId{1u};

std::unique_ptr<LocalJsonAchievementBackend> g_backend;
std::unique_ptr<AchievementTrackerCore> g_tracker;

struct CallbackScope {
    bool active = false;
    CallbackScope() noexcept {
        g_inFlightCallbacks.fetch_add(1, std::memory_order_acq_rel);
        active = g_installed.load(std::memory_order_acquire) && (g_tracker != nullptr);
    }
    ~CallbackScope() noexcept {
        g_inFlightCallbacks.fetch_sub(1, std::memory_order_release);
    }
    CallbackScope(const CallbackScope&) = delete;
    CallbackScope& operator=(const CallbackScope&) = delete;
};

// Thread-local damage context passed cleanly from ApplyWeaponDamage / AreaSplashDmg / FlameConeDmg / TimeBombExplode into ApplyDamage.
struct ThreadDamageContext {
    void* sourcePtr = nullptr;
    void* ownerPtr = nullptr;
    uint32_t ammoId = 0u;
    uint32_t splashWaveId = 0u;
    bool inFlameCone = false;
    bool inMineOrC4 = false;
    int depth = 0;
};
thread_local ThreadDamageContext t_dmgCtx{};

// Hook target slots & originals
void* g_applyDamageTarget = nullptr;
void* g_applyWeaponDamageTarget = nullptr;
void* g_flameConeDmgTarget = nullptr;
void* g_areaSplashDmgTarget = nullptr;
void* g_dialogStartTarget = nullptr;
void* g_setMissionExtroTarget = nullptr;
void* g_missionStateExecTarget = nullptr;
void* g_missionConsoleTarget = nullptr;
void* g_bunkerConsoleTarget = nullptr;
void* g_unitSetPlayerTarget = nullptr;
void* g_unitThrowSmokeTarget = nullptr;
void* g_charClimbOnStartTarget = nullptr;
void* g_charFernglasOnStartTarget = nullptr;
void* g_charFernglasOnEndTarget = nullptr;
void* g_charPickUpObjectTarget = nullptr;
void* g_rpgCharUseItemTarget = nullptr;
void* g_timeBombExplodeTarget = nullptr;

std::atomic<ApplyDamageFn> g_origApplyDamage{nullptr};
std::atomic<ApplyWeaponDamageFn> g_origApplyWeaponDamage{nullptr};
std::atomic<FlameConeDmgFn> g_origFlameConeDmg{nullptr};
std::atomic<AreaSplashDmgFn> g_origAreaSplashDmg{nullptr};
std::atomic<DialogStartFn> g_origDialogStart{nullptr};
std::atomic<SetMissionExtroFn> g_origSetMissionExtro{nullptr};
std::atomic<MissionStateExecFn> g_origMissionStateExec{nullptr};
std::atomic<MissionConsoleDispatchFn> g_origMissionConsole{nullptr};
std::atomic<BunkerConsoleDispatchFn> g_origBunkerConsole{nullptr};
std::atomic<UnitSetPlayerFn> g_origUnitSetPlayer{nullptr};
std::atomic<UnitThrowSmokeFn> g_origUnitThrowSmoke{nullptr};
std::atomic<CharScriptVoidFn> g_origCharClimbOnStart{nullptr};
std::atomic<CharScriptVoidFn> g_origCharFernglasOnStart{nullptr};
std::atomic<CharScriptVoidFn> g_origCharFernglasOnEnd{nullptr};
std::atomic<CharPickUpObjectFn> g_origCharPickUpObject{nullptr};
std::atomic<RpgCharUseItemFn> g_origRpgCharUseItem{nullptr};
std::atomic<TimeBombExplodeFn> g_origTimeBombExplode{nullptr};

bool SafeReadU32Seh(const void* base, size_t offset, uint32_t& out) noexcept {
    if (!base) return false;
    __try {
        std::memcpy(&out, static_cast<const uint8_t*>(base) + offset, sizeof(out));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadPtrSeh(const void* base, size_t offset, const void*& out) noexcept {
    if (!base) return false;
    __try {
        std::memcpy(&out, static_cast<const uint8_t*>(base) + offset, sizeof(out));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadPosSeh(const void* obj, float outPos[3]) noexcept {
    if (!obj) return false;
    __try {
        const auto* b = static_cast<const uint8_t*>(obj);
        std::memcpy(&outPos[0], b + kObjPosXOffset, sizeof(float));
        std::memcpy(&outPos[1], b + kObjPosYOffset, sizeof(float));
        std::memcpy(&outPos[2], b + kObjPosZOffset, sizeof(float));
        return std::isfinite(outPos[0]) && std::isfinite(outPos[1]) && std::isfinite(outPos[2]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeCallIsDestroyedSeh(void* obj) noexcept {
    if (!obj) return true;
    __try {
        using IsDestroyedFn = uint8_t(__thiscall*)(void*);
        const auto* const* vtable = *reinterpret_cast<const void* const* const*>(obj);
        if (!vtable || !vtable[kVfuncIsDestroyedSlot]) return false;
        auto fn = reinterpret_cast<IsDestroyedFn>(const_cast<void*>(vtable[kVfuncIsDestroyedSlot]));
        return fn(obj) != 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const void* SafeGetLocalPlayerSeh() noexcept {
    const uintptr_t playerLibSlot = g_playerLibrarySlotAddr.load(std::memory_order_acquire);
    if (playerLibSlot == 0u) {
        return nullptr;
    }
    __try {
        const void* const playerLib = *reinterpret_cast<const void* const*>(playerLibSlot);
        return ResolveLocalPlayer(playerLib);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool IsPartyObjectOwnedByPlayer(const void* obj, const void* localPlayer) noexcept {
    if (!obj || !localPlayer) return false;
    const void* ownerPlayer = nullptr;
    if (!SafeReadPtrSeh(obj, kObjPartyPlayerOffset, ownerPlayer)) {
        return false;
    }
    return ownerPlayer == localPlayer;
}

bool IsPartyObjectHostileToPlayer(const void* obj, const void* localPlayer) noexcept {
    if (!obj || !localPlayer) return false;
    const void* objPlayer = nullptr;
    if (!SafeReadPtrSeh(obj, kObjPartyPlayerOffset, objPlayer) || objPlayer == nullptr) {
        return false;
    }
    if (objPlayer == localPlayer) {
        return false;
    }
    // Check player faction type at [player + 0x48]: 1/3 = human/local; 2 = neutral/civilian?
    // Even simpler: non-local player pointer with classType Unit/Char/AirUnit is non-player;
    // exclude neutral civilians (playerType == 2 checked at 0x5C16D0).
    uint32_t playerType = 0u;
    if (SafeReadU32Seh(objPlayer, kPlayerIsLocalFlagOffset, playerType) && playerType == 2u) {
        return false;
    }
    return true;
}

uint32_t ReadCharFlyTimerMs(const void* charObj) noexcept {
    if (!charObj) return 0u;
    const void* rpgChar = nullptr;
    if (!SafeReadPtrSeh(charObj, kCharRpgOffset, rpgChar) || !rpgChar) {
        return 0u;
    }
    uint32_t timerMs = 0u;
    return SafeReadU32Seh(rpgChar, kCharRpgFlyTimerOffset, timerMs) ? timerMs : 0u;
}

// Matches retail CY2KKIRpgChar::HasSkill (0x604930): checks two skill slots at [rpgChar + 0x58] and [rpgChar + 0x5C].
bool SafeCharHasSkillSeh(const void* charObj, uint32_t skillId) noexcept {
    if (!charObj) return false;
    const void* rpgChar = nullptr;
    if (!SafeReadPtrSeh(charObj, kCharRpgOffset, rpgChar) || !rpgChar) {
        return false;
    }
    uint32_t s0 = 0u;
    uint32_t s1 = 0u;
    if (SafeReadU32Seh(rpgChar, kCharRpgSkill0Offset, s0) && s0 == skillId) {
        return true;
    }
    if (SafeReadU32Seh(rpgChar, kCharRpgSkill1Offset, s1) && s1 == skillId) {
        return true;
    }
    return false;
}

// Queries ObjectLibrary for `targetObjId`. Returns true iff ObjectLibrary was read cleanly
// (`outActive` then reports whether the object is still active & non-destroyed); returns false on read/SEH failure.
bool SafeQueryObjectActiveInLibrarySeh(uint32_t targetObjId, bool& outActive) noexcept {
    outActive = true;
    const uintptr_t objLibSlot = g_objectLibrarySlotAddr.load(std::memory_order_acquire);
    if (objLibSlot == 0u || targetObjId == 0u) {
        return false;
    }
    __try {
        const void* const objLib = *reinterpret_cast<const void* const*>(objLibSlot);
        if (!objLib) return false;

        const auto* const libBytes = static_cast<const uint8_t*>(objLib);
        uintptr_t beginAddr = 0u;
        uintptr_t endAddr = 0u;
        std::memcpy(&beginAddr, libBytes + kObjectLibraryVecBeginOffset, sizeof(beginAddr));
        std::memcpy(&endAddr, libBytes + kObjectLibraryVecEndOffset, sizeof(endAddr));
        if (beginAddr == 0u || endAddr <= beginAddr || ((endAddr - beginAddr) % sizeof(void*)) != 0u) {
            return false;
        }
        const size_t count = (endAddr - beginAddr) / sizeof(void*);
        if (count == 0u || count > kMaxObjectLibraryEntries) {
            return false;
        }

        const auto* const objects = reinterpret_cast<void* const*>(beginAddr);
        for (size_t i = 0u; i < count; ++i) {
            void* const obj = objects[i];
            if (!obj) continue;
            uint32_t id = 0u;
            std::memcpy(&id, static_cast<const uint8_t*>(obj) + kObjIdOffset, sizeof(id));
            if (id != targetObjId) continue;
            uint8_t active = 0u;
            std::memcpy(&active, static_cast<const uint8_t*>(obj) + kLootObjActiveFlagOffset, sizeof(active));
            if (active != 0u && !SafeCallIsDestroyedSeh(obj)) {
                outActive = true;
                return true;
            }
        }
        outActive = false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outActive = true;
        return false;
    }
}

// Extracts owner CY2KKIChar* from a CY2KKISkriptElement_Char_* object.
// Verified in CY2KKIChar_Disarm::OnStart (0x58D588): call 0x6A4BD0 returns [elem + 0x10] (or similar);
// we safely read owner via [elem + 0x10] -> [owner - 0x14] checked for classType == 4.
const void* SafeResolveScriptCharOwnerSeh(const void* scriptElem) noexcept {
    if (!scriptElem) return nullptr;
    __try {
        // Check candidate owner offsets (+0x10, +0x14, +0x18, +0x0C) for a pointer whose [p-0x14] or [p] has classType == 4.
        static constexpr size_t kOffsets[] = {0x10u, 0x0Cu, 0x14u, 0x18u, 0x20u};
        for (size_t off : kOffsets) {
            const uint8_t* raw = nullptr;
            std::memcpy(&raw, static_cast<const uint8_t*>(scriptElem) + off, sizeof(raw));
            if (!raw || reinterpret_cast<uintptr_t>(raw) < 0x10000u) continue;
            // Direct CY2KKIChar*
            uint32_t ct = 0u;
            std::memcpy(&ct, raw + kObjClassTypeOffset, sizeof(ct));
            if (ct == kAchObjClassChar) {
                return raw;
            }
            // Adjusted subobject ptr (eax - 0x14 pattern seen at 0x58D591)
            const uint8_t* adj = raw - 0x14u;
            std::memcpy(&ct, adj + kObjClassTypeOffset, sizeof(ct));
            if (ct == kAchObjClassChar) {
                return adj;
            }
        }
        return nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

struct HostileCrewVehicleSnapshot {
    void* unitPtr = nullptr;
    uint32_t unitObjId = 0u;
};

// Scans active ObjectLibrary BEFORE ApplyDamage runs for an intact hostile CY2KKIUnit holding `ch`
// in its crew/passenger lists (+0x438 / +0x43C), so we still know the vehicle even if OnDestroy unlinks `ch`.
HostileCrewVehicleSnapshot SafeFindIntactHostileVehicleHoldingCharSeh(
    const void* ch,
    const void* localPlayer
) noexcept {
    HostileCrewVehicleSnapshot snap{};
    const uintptr_t objLibSlot = g_objectLibrarySlotAddr.load(std::memory_order_acquire);
    if (objLibSlot == 0u || !ch || !localPlayer) {
        return snap;
    }
    __try {
        const void* const objLib = *reinterpret_cast<const void* const*>(objLibSlot);
        if (!objLib) return snap;

        const auto* const libBytes = static_cast<const uint8_t*>(objLib);
        uintptr_t beginAddr = 0u;
        uintptr_t endAddr = 0u;
        std::memcpy(&beginAddr, libBytes + kObjectLibraryVecBeginOffset, sizeof(beginAddr));
        std::memcpy(&endAddr, libBytes + kObjectLibraryVecEndOffset, sizeof(endAddr));
        if (beginAddr == 0u || endAddr <= beginAddr || ((endAddr - beginAddr) % sizeof(void*)) != 0u) {
            return snap;
        }
        const size_t count = (endAddr - beginAddr) / sizeof(void*);
        if (count == 0u || count > kMaxObjectLibraryEntries) {
            return snap;
        }

        const auto* const objects = reinterpret_cast<void* const*>(beginAddr);
        for (size_t i = 0u; i < count; ++i) {
            void* const obj = objects[i];
            if (!obj) continue;
            uint32_t cls = 0u;
            std::memcpy(&cls, static_cast<const uint8_t*>(obj) + kObjClassTypeOffset, sizeof(cls));
            if (cls != kAchObjClassUnit && cls != kAchObjClassAirUnit) continue;
            if (!IsPartyObjectHostileToPlayer(obj, localPlayer)) continue;
            if (SafeCallIsDestroyedSeh(obj)) continue;

            const size_t listOffsets[2] = {kUnitCrewListOffset, kUnitPassListOffset};
            for (size_t listOff : listOffsets) {
                const uint8_t* head = nullptr;
                std::memcpy(&head, static_cast<const uint8_t*>(obj) + listOff, sizeof(head));
                if (!head) continue;
                const uint8_t* node = nullptr;
                std::memcpy(&node, head, sizeof(node));
                for (uint32_t step = 0u; node != nullptr && node != head && step < 32u; ++step) {
                    const void* member = nullptr;
                    std::memcpy(&member, node + 0x10u, sizeof(member));
                    if (member == ch) {
                        uint32_t unitObjId = 0u;
                        std::memcpy(&unitObjId, static_cast<const uint8_t*>(obj) + kObjIdOffset, sizeof(unitObjId));
                        snap.unitPtr = obj;
                        snap.unitObjId = unitObjId;
                        return snap;
                    }
                    std::memcpy(&node, node, sizeof(node));
                }
            }
        }
        return snap;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return {};
    }
}

// Checks AFTER ApplyDamage runs that a pre-snapshotted vehicle is still intact and has zero remaining living crew.
bool SafeIsVehicleIntactAndCrewlessSeh(void* unit, const void* deadChar) noexcept {
    if (!unit) return false;
    __try {
        if (SafeCallIsDestroyedSeh(unit)) return false;
        const size_t listOffsets[2] = {kUnitCrewListOffset, kUnitPassListOffset};
        for (size_t listOff : listOffsets) {
            const uint8_t* head = nullptr;
            std::memcpy(&head, static_cast<const uint8_t*>(unit) + listOff, sizeof(head));
            if (!head) continue;
            const uint8_t* node = nullptr;
            std::memcpy(&node, head, sizeof(node));
            for (uint32_t step = 0u; node != nullptr && node != head && step < 32u; ++step) {
                const void* member = nullptr;
                std::memcpy(&member, node + 0x10u, sizeof(member));
                if (member != nullptr && member != deadChar) {
                    uint8_t alive = 0u;
                    std::memcpy(&alive, static_cast<const uint8_t*>(member) + kCharAliveFlagOffset, sizeof(alive));
                    if (alive != 0u && !SafeCallIsDestroyedSeh(const_cast<void*>(member))) {
                        return false;
                    }
                }
                std::memcpy(&node, node, sizeof(node));
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Resolves owning CY2KKIChar objectId for a CY2KKIRpgChar* by scanning active ObjectLibrary ([char + 0x320] == rpgChar).
uint32_t SafeFindCharIdForRpgCharSeh(const void* rpgChar) noexcept {
    const uintptr_t objLibSlot = g_objectLibrarySlotAddr.load(std::memory_order_acquire);
    if (objLibSlot == 0u || !rpgChar) {
        return 0u;
    }
    __try {
        const void* const objLib = *reinterpret_cast<const void* const*>(objLibSlot);
        if (!objLib) return 0u;

        const auto* const libBytes = static_cast<const uint8_t*>(objLib);
        uintptr_t beginAddr = 0u;
        uintptr_t endAddr = 0u;
        std::memcpy(&beginAddr, libBytes + kObjectLibraryVecBeginOffset, sizeof(beginAddr));
        std::memcpy(&endAddr, libBytes + kObjectLibraryVecEndOffset, sizeof(endAddr));
        if (beginAddr == 0u || endAddr <= beginAddr || ((endAddr - beginAddr) % sizeof(void*)) != 0u) {
            return 0u;
        }
        const size_t count = (endAddr - beginAddr) / sizeof(void*);
        if (count == 0u || count > kMaxObjectLibraryEntries) {
            return 0u;
        }

        const auto* const objects = reinterpret_cast<void* const*>(beginAddr);
        for (size_t i = 0u; i < count; ++i) {
            const void* const obj = objects[i];
            if (!obj) continue;
            uint32_t cls = 0u;
            std::memcpy(&cls, static_cast<const uint8_t*>(obj) + kObjClassTypeOffset, sizeof(cls));
            if (cls != kAchObjClassChar) continue;
            const void* objRpg = nullptr;
            std::memcpy(&objRpg, static_cast<const uint8_t*>(obj) + kCharRpgOffset, sizeof(objRpg));
            if (objRpg == rpgChar) {
                uint32_t charId = 0u;
                std::memcpy(&charId, static_cast<const uint8_t*>(obj) + kObjIdOffset, sizeof(charId));
                return charId;
            }
        }
        return 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
}

// Scans active ObjectLibrary for Mission 7's lone ANIM_TIGER (olbId == 4001) visible to localPlayer.
bool SafeCheckTigerVisibleToPlayerSeh() noexcept {
    const uintptr_t objLibSlot = g_objectLibrarySlotAddr.load(std::memory_order_acquire);
    const void* const localPlayer = SafeGetLocalPlayerSeh();
    if (objLibSlot == 0u || !localPlayer) {
        return false;
    }
    __try {
        const void* const objLib = *reinterpret_cast<const void* const*>(objLibSlot);
        if (!objLib) return false;

        const auto* const libBytes = static_cast<const uint8_t*>(objLib);
        uintptr_t beginAddr = 0u;
        uintptr_t endAddr = 0u;
        std::memcpy(&beginAddr, libBytes + kObjectLibraryVecBeginOffset, sizeof(beginAddr));
        std::memcpy(&endAddr, libBytes + kObjectLibraryVecEndOffset, sizeof(endAddr));
        if (beginAddr == 0u || endAddr <= beginAddr || ((endAddr - beginAddr) % sizeof(void*)) != 0u) {
            return false;
        }
        const size_t count = (endAddr - beginAddr) / sizeof(void*);
        if (count == 0u || count > kMaxObjectLibraryEntries) {
            return false;
        }

        const auto* const objects = reinterpret_cast<const void* const*>(beginAddr);
        for (size_t i = 0u; i < count; ++i) {
            const void* const obj = objects[i];
            if (!obj) continue;
            const auto* const b = static_cast<const uint8_t*>(obj);
            uint32_t cls = 0u;
            uint32_t olbId = 0u;
            std::memcpy(&cls, b + kObjClassTypeOffset, sizeof(cls));
            std::memcpy(&olbId, b + kObjOlbIdOffset, sizeof(olbId));
            if (cls != kAchObjClassAnim || olbId != kAchOlbAnimTiger) {
                continue;
            }
            uint8_t active = 0u;
            uint8_t visible = 0u;
            std::memcpy(&active, b + kLootObjActiveFlagOffset, sizeof(active));
            std::memcpy(&visible, b + kLootObjVisibleFlagOffset, sizeof(visible));
            if (active == 0u || visible == 0u) {
                continue;
            }
            RetailVisibilityList visList{};
            std::memcpy(&visList, b + kLootObjVisibilityListOffset, sizeof(visList));
            if (VisibilityListContains(&visList, localPlayer)) {
                return true;
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeExtractDialogNameSeh(void* dialogLib, std::string& outName) noexcept {
    if (!dialogLib) return false;
    __try {
        const auto* const b = static_cast<const uint8_t*>(dialogLib);
        int32_t activeIdx = -1;
        uintptr_t vecBegin = 0u;
        uintptr_t vecEnd = 0u;
        std::memcpy(&activeIdx, b + kDialogLibActiveIdxOff, sizeof(activeIdx));
        std::memcpy(&vecBegin, b + kDialogLibVecBeginOff, sizeof(vecBegin));
        std::memcpy(&vecEnd, b + kDialogLibVecEndOff, sizeof(vecEnd));
        if (activeIdx < 0 || vecBegin == 0u || vecEnd <= vecBegin) {
            return false;
        }
        const size_t entryCount = (vecEnd - vecBegin) / kDialogEntryStride;
        if (static_cast<size_t>(activeIdx) >= entryCount) {
            return false;
        }
        const uint8_t* const entry =
            reinterpret_cast<const uint8_t*>(vecBegin) + static_cast<size_t>(activeIdx) * kDialogEntryStride;
        Msvc6StringByVal nameStr{};
        std::memcpy(&nameStr, entry + kDialogEntryNameOff, sizeof(nameStr));
        return ExtractMsvc6StringSafe(nameStr, outName);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::wstring ResolveSaveFilePathW(const std::string& retailPath, const std::wstring& exeDir) {
    // Reuse ResolveSidecarPathW logic by stripping ".bwscorch" suffix cleanly.
    const std::wstring scorch = ResolveSidecarPathW(retailPath, exeDir);
    constexpr wchar_t kSuffix[] = L".bwscorch";
    constexpr size_t kSuffixLen = (sizeof(kSuffix) / sizeof(wchar_t)) - 1u;
    if (scorch.size() <= kSuffixLen) {
        return {};
    }
    if (scorch.compare(scorch.size() - kSuffixLen, kSuffixLen, kSuffix) != 0) {
        return {};
    }
    return scorch.substr(0u, scorch.size() - kSuffixLen);
}

bool QueryFileFingerprint(const std::wstring& path, uint64_t& outSize, uint64_t& outMtime) noexcept {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }
    outSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32u) | static_cast<uint64_t>(fad.nFileSizeLow);
    outMtime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32u) |
               static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
    return true;
}

void PushAchievementToastToDdraw(AchievementId id) {
    const AchievementDef* def = GetAchievementDef(id);
    if (!def) {
        return;
    }
    const bool isRu = (Runtime::GetBuildInfo().build == GameBuild::Retail_112178_RU);
    BwDx7AchievementToast toast{};
    toast.structSize = sizeof(BwDx7AchievementToast);
    toast.iconIndex = def->iconIndex;
    toast.language = isRu ? dx7_bridge::kPauseBannerLangRu : dx7_bridge::kPauseBannerLangEn;
    toast.flags = 0u;
    const char* title = isRu ? def->titleRu : def->titleEn;
    if (title) {
        std::strncpy(toast.titleUtf8, title, sizeof(toast.titleUtf8) - 1u);
        toast.titleUtf8[sizeof(toast.titleUtf8) - 1u] = '\0';
    }
    GetRenderPassBridgeClient().PushAchievementToast(toast);
}

// ---------------------------------------------------------------------------
// Detours
// ---------------------------------------------------------------------------

void __fastcall HookedApplyWeaponDamage(void* self, void* /*edx*/, void* ammoSource, float dist) {
    CallbackScope scope;
    const ThreadDamageContext prev = t_dmgCtx;
    t_dmgCtx.depth = prev.depth + 1;
    t_dmgCtx.sourcePtr = ammoSource;
    t_dmgCtx.ownerPtr = nullptr;
    t_dmgCtx.ammoId = 0u;
    if (ammoSource) {
        const void* owner = nullptr;
        uint32_t ammoId = 0u;
        if (SafeReadPtrSeh(ammoSource, kAmmoSourceOwnerOffset, owner)) {
            t_dmgCtx.ownerPtr = const_cast<void*>(owner);
        }
        if (SafeReadU32Seh(ammoSource, kAmmoSourceIdOffset, ammoId)) {
            t_dmgCtx.ammoId = ammoId;
        }
    }

    ApplyWeaponDamageFn orig = g_origApplyWeaponDamage.load(std::memory_order_acquire);
    if (orig) {
        orig(self, ammoSource, dist);
    }

    t_dmgCtx = prev;
}

void __cdecl HookedFlameConeDmg(
    void* p0, void* p1, void* p2, float f3, float f4, float f5, float f6, void* p7, void* p8
) {
    CallbackScope scope;
    const ThreadDamageContext prev = t_dmgCtx;
    t_dmgCtx.depth = prev.depth + 1;
    t_dmgCtx.inFlameCone = true;
    t_dmgCtx.ammoId = kAchAmmoFlamer;
    if (p7) {
        t_dmgCtx.sourcePtr = p7;
        const void* owner = nullptr;
        if (SafeReadPtrSeh(p7, kAmmoSourceOwnerOffset, owner) && owner) {
            t_dmgCtx.ownerPtr = const_cast<void*>(owner);
        } else {
            t_dmgCtx.ownerPtr = p7;
        }
    }

    FlameConeDmgFn orig = g_origFlameConeDmg.load(std::memory_order_acquire);
    if (orig) {
        orig(p0, p1, p2, f3, f4, f5, f6, p7, p8);
    }

    t_dmgCtx = prev;
}

void __cdecl HookedAreaSplashDmg(
    float x, float y, float z, float radius,
    float charHp, float objHp, float armDmg, float pen,
    void* source, uint32_t flags
) {
    CallbackScope scope;
    const ThreadDamageContext prev = t_dmgCtx;
    t_dmgCtx.depth = prev.depth + 1;
    t_dmgCtx.splashWaveId = g_nextSplashWaveId.fetch_add(1u, std::memory_order_relaxed);
    t_dmgCtx.sourcePtr = source;
    t_dmgCtx.ownerPtr = nullptr;
    t_dmgCtx.ammoId = 0u;
    if (source) {
        uint32_t srcClass = 0u;
        if (SafeReadU32Seh(source, kObjClassTypeOffset, srcClass) &&
            (srcClass == kAchObjClassMine || srcClass == kAchObjClassTimeBomb)) {
            t_dmgCtx.inMineOrC4 = true;
            t_dmgCtx.ownerPtr = source;
        } else {
            const void* owner = nullptr;
            uint32_t ammoId = 0u;
            if (SafeReadPtrSeh(source, kAmmoSourceOwnerOffset, owner)) {
                t_dmgCtx.ownerPtr = const_cast<void*>(owner);
            }
            if (SafeReadU32Seh(source, kAmmoSourceIdOffset, ammoId)) {
                t_dmgCtx.ammoId = ammoId;
            }
        }
    }

    AreaSplashDmgFn orig = g_origAreaSplashDmg.load(std::memory_order_acquire);
    if (orig) {
        orig(x, y, z, radius, charHp, objHp, armDmg, pen, source, flags);
    }

    t_dmgCtx = prev;
}

void __fastcall HookedTimeBombExplode(void* timeBomb, void* /*edx*/) {
    CallbackScope scope;
    const ThreadDamageContext prev = t_dmgCtx;
    t_dmgCtx.depth = prev.depth + 1;
    t_dmgCtx.inMineOrC4 = true;
    t_dmgCtx.ownerPtr = timeBomb;

    TimeBombExplodeFn orig = g_origTimeBombExplode.load(std::memory_order_acquire);
    if (orig) {
        orig(timeBomb);
    }

    t_dmgCtx = prev;
}

void __fastcall HookedApplyDamage(void* victim, void* /*edx*/, RetailDamageInfoPod dmg) {
    CallbackScope scope;
    const bool wasDestroyed = SafeCallIsDestroyedSeh(victim);

    // Pre-snapshot hostile vehicle holding this soldier BEFORE orig(victim, dmg) runs,
    // because CY2KKIChar::OnDestroy can unlink a dead crewman from the vehicle's crew lists.
    HostileCrewVehicleSnapshot preCrewVehicle{};
    const void* const preLocalPlayer =
        (!wasDestroyed && scope.active && IsSafeSinglePlayerSession())
            ? SafeGetLocalPlayerSeh()
            : nullptr;
    if (preLocalPlayer != nullptr) {
        uint32_t preClass = 0u;
        if (SafeReadU32Seh(victim, kObjClassTypeOffset, preClass) &&
            preClass == kAchObjClassChar &&
            IsPartyObjectHostileToPlayer(victim, preLocalPlayer)) {
            preCrewVehicle = SafeFindIntactHostileVehicleHoldingCharSeh(victim, preLocalPlayer);
        }
    }

    ApplyDamageFn orig = g_origApplyDamage.load(std::memory_order_acquire);
    if (!orig) {
        return;
    }
    orig(victim, dmg);

    if (!g_installed.load(std::memory_order_acquire) || !g_tracker || wasDestroyed) {
        return;
    }

    const bool isSafeSp = IsSafeSinglePlayerSession();
    if (!isSafeSp) {
        return;
    }

    const void* const localPlayer = SafeGetLocalPlayerSeh();
    if (!localPlayer) {
        return;
    }

    uint32_t victimClass = 0u;
    uint32_t victimOlbId = 0u;
    uint32_t victimObjId = 0u;
    if (!SafeReadU32Seh(victim, kObjClassTypeOffset, victimClass) ||
        !SafeReadU32Seh(victim, kObjOlbIdOffset, victimOlbId) ||
        !SafeReadU32Seh(victim, kObjIdOffset, victimObjId)) {
        return;
    }

    const uint64_t nowMs = GetTickCount64();

    // Resolve attacker object from thread-local damage context or DamageInfo[6] (source ptr).
    const void* attackerObj = t_dmgCtx.ownerPtr;
    if (!attackerObj && dmg.words[6] > 0x10000u) {
        const void* dmgSrc = reinterpret_cast<const void*>(static_cast<uintptr_t>(dmg.words[6]));
        const void* resolved = nullptr;
        if (SafeReadPtrSeh(dmgSrc, kAmmoSourceOwnerOffset, resolved) && resolved) {
            attackerObj = resolved;
        } else {
            attackerObj = dmgSrc;
        }
    }

    // Track enemy hits on player ground vehicles for #6 Smoke Break.
    if ((victimClass == kAchObjClassUnit || victimClass == kAchObjClassAirUnit) &&
        IsPartyObjectOwnedByPlayer(victim, localPlayer)) {
        if (attackerObj != nullptr && IsPartyObjectHostileToPlayer(attackerObj, localPlayer)) {
            g_tracker->OnPlayerUnitDamagedByEnemy(victimObjId, nowMs);
        }
        return;
    }

    const bool nowDestroyed = SafeCallIsDestroyedSeh(victim);
    if (!nowDestroyed) {
        return;
    }

    const bool attackerIsPlayer =
        (attackerObj != nullptr && IsPartyObjectOwnedByPlayer(attackerObj, localPlayer)) ||
        (t_dmgCtx.inMineOrC4 && attackerObj != nullptr && IsPartyObjectOwnedByPlayer(attackerObj, localPlayer));

    const bool victimIsHostile = IsPartyObjectHostileToPlayer(victim, localPlayer);

    // #11 Everybody Out! detection: if a hostile soldier inside an intact enemy vehicle was just killed by player,
    // verify the pre-snapshotted vehicle is still intact and now has zero living enemy crew.
    if (attackerIsPlayer && victimIsHostile && victimClass == kAchObjClassChar &&
        preCrewVehicle.unitPtr != nullptr && preCrewVehicle.unitObjId != 0u) {
        if (SafeIsVehicleIntactAndCrewlessSeh(preCrewVehicle.unitPtr, victim)) {
            g_tracker->OnEnemyVehicleCrewEliminatedIntact(preCrewVehicle.unitObjId);
        }
    }

    AchievementKillEvent evt{};
    evt.nowMs = nowMs;
    evt.victimClassType = victimClass;
    evt.victimOlbId = victimOlbId;
    evt.victimObjectId = victimObjId;
    evt.victimIsHostile = victimIsHostile;
    evt.attackerIsPlayer = attackerIsPlayer;
    evt.ammoId = t_dmgCtx.ammoId;
    evt.splashWaveId = t_dmgCtx.splashWaveId;
    evt.viaFlameCone = t_dmgCtx.inFlameCone;
    evt.viaPlayerMineOrC4 = t_dmgCtx.inMineOrC4 && attackerIsPlayer;

    if (attackerObj) {
        SafeReadU32Seh(attackerObj, kObjIdOffset, evt.attackerObjectId);
        uint32_t attackerClass = 0u;
        if (SafeReadU32Seh(attackerObj, kObjClassTypeOffset, attackerClass) &&
            attackerClass == kAchObjClassChar) {
            evt.attackerFlyTimerMs = ReadCharFlyTimerMs(attackerObj);
        }
        float posA[3]{};
        float posV[3]{};
        if (SafeReadPosSeh(attackerObj, posA) && SafeReadPosSeh(victim, posV)) {
            const float dx = posA[0] - posV[0];
            const float dy = posA[1] - posV[1];
            const float dz = posA[2] - posV[2];
            evt.distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        }
    }

    g_tracker->OnKillEvent(evt, isSafeSp);
}

HRESULT __fastcall HookedDialogStart(void* dialogLib, void* /*edx*/, uint32_t dialogId) {
    CallbackScope scope;
    DialogStartFn orig = g_origDialogStart.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    const HRESULT hr = orig(dialogLib, dialogId);
    if (SUCCEEDED(hr) && scope.active) {
        std::string dialogName;
        if (SafeExtractDialogNameSeh(dialogLib, dialogName) && !dialogName.empty()) {
            g_tracker->OnDialogStarted(dialogName, IsSafeSinglePlayerSession());
        }
    }
    return hr;
}

HRESULT __fastcall HookedSetMissionExtro(void* eventObj, void* /*edx*/) {
    CallbackScope scope;
    uint32_t extroNumber = 0u;
    if (eventObj) {
        SafeReadU32Seh(eventObj, kEventExtroNumberOff, extroNumber);
    }
    SetMissionExtroFn orig = g_origSetMissionExtro.load(std::memory_order_acquire);
    const HRESULT hr = orig ? orig(eventObj) : S_OK;
    if (scope.active && extroNumber != 0u) {
        g_tracker->OnMissionExtroExecuted(extroNumber, IsSafeSinglePlayerSession());
    }
    return hr;
}

HRESULT __fastcall HookedMissionStateExec(void* eventObj, void* /*edx*/) {
    CallbackScope scope;
    uint32_t stateCode = 0xFFFFFFFFu;
    if (eventObj) {
        SafeReadU32Seh(eventObj, kEventMissionStateOff, stateCode);
    }
    MissionStateExecFn orig = g_origMissionStateExec.load(std::memory_order_acquire);
    const HRESULT hr = orig ? orig(eventObj) : S_OK;
    if (scope.active && stateCode != 0xFFFFFFFFu) {
        g_tracker->OnMissionStateExecuted(stateCode, IsSafeSinglePlayerSession());
    }
    return hr;
}

void __fastcall HookedMissionConsoleDispatch(
    void* mission,
    void* /*edx*/,
    uint32_t cmdId,
    Msvc6StringByVal argStr
) {
    CallbackScope scope;
    if (scope.active) {
        g_tracker->OnMissionConsoleCommand(cmdId);
    }
    MissionConsoleDispatchFn orig = g_origMissionConsole.load(std::memory_order_acquire);
    if (orig) {
        orig(mission, cmdId, argStr);
    }
}

uint8_t __fastcall HookedBunkerConsoleDispatch(
    void* bunker,
    void* /*edx*/,
    uint32_t cmdId,
    Msvc6StringByVal argStr
) {
    CallbackScope scope;
    if (scope.active) {
        g_tracker->OnBunkerConsoleCommand(cmdId);
    }
    BunkerConsoleDispatchFn orig = g_origBunkerConsole.load(std::memory_order_acquire);
    return orig ? orig(bunker, cmdId, argStr) : 0u;
}

void __fastcall HookedUnitSetPlayer(void* unit, void* /*edx*/, void* newPlayer) {
    CallbackScope scope;
    const void* const localPlayer = SafeGetLocalPlayerSeh();
    const bool wasPlayerOwned = IsPartyObjectOwnedByPlayer(unit, localPlayer);
    uint32_t unitObjId = 0u;
    uint32_t unitOlbId = 0u;
    SafeReadU32Seh(unit, kObjIdOffset, unitObjId);
    SafeReadU32Seh(unit, kObjOlbIdOffset, unitOlbId);

    UnitSetPlayerFn orig = g_origUnitSetPlayer.load(std::memory_order_acquire);
    if (orig) {
        orig(unit, newPlayer);
    }

    if (scope.active &&
        localPlayer != nullptr && newPlayer == localPlayer && !SafeCallIsDestroyedSeh(unit)) {
        g_tracker->OnUnitOwnershipTransferredToPlayer(
            unitObjId,
            unitOlbId,
            wasPlayerOwned,
            IsSafeSinglePlayerSession()
        );
    }
}

void __fastcall HookedUnitThrowSmoke(void* unit, void* /*edx*/, uint32_t arg1, uint32_t arg2) {
    CallbackScope scope;
    UnitThrowSmokeFn orig = g_origUnitThrowSmoke.load(std::memory_order_acquire);
    if (orig) {
        orig(unit, arg1, arg2);
    }
    if (scope.active && IsSafeSinglePlayerSession()) {
        const void* const localPlayer = SafeGetLocalPlayerSeh();
        if (IsPartyObjectOwnedByPlayer(unit, localPlayer)) {
            uint32_t unitObjId = 0u;
            if (SafeReadU32Seh(unit, kObjIdOffset, unitObjId)) {
                g_tracker->OnPlayerUnitThrewSmoke(unitObjId, GetTickCount64());
            }
        }
    }
}

void __fastcall HookedCharClimbOnStart(void* scriptElem, void* /*edx*/) {
    CallbackScope scope;
    CharScriptVoidFn orig = g_origCharClimbOnStart.load(std::memory_order_acquire);
    if (orig) {
        orig(scriptElem);
    }
    if (scope.active && IsSafeSinglePlayerSession()) {
        const void* const ch = SafeResolveScriptCharOwnerSeh(scriptElem);
        const void* const localPlayer = SafeGetLocalPlayerSeh();
        if (ch && IsPartyObjectOwnedByPlayer(ch, localPlayer)) {
            uint32_t charId = 0u;
            if (SafeReadU32Seh(ch, kObjIdOffset, charId)) {
                g_tracker->OnPlayerCharClimbed(charId, GetTickCount64());
            }
        }
    }
}

void __fastcall HookedCharFernglasOnStart(void* scriptElem, void* /*edx*/) {
    CallbackScope scope;
    CharScriptVoidFn orig = g_origCharFernglasOnStart.load(std::memory_order_acquire);
    if (orig) {
        orig(scriptElem);
    }
    if (scope.active && IsSafeSinglePlayerSession()) {
        const void* const ch = SafeResolveScriptCharOwnerSeh(scriptElem);
        const void* const localPlayer = SafeGetLocalPlayerSeh();
        if (ch && IsPartyObjectOwnedByPlayer(ch, localPlayer)) {
            uint32_t charId = 0u;
            if (SafeReadU32Seh(ch, kObjIdOffset, charId)) {
                g_tracker->OnPlayerCharFernglasStart(charId, GetTickCount64());
            }
        }
    }
}

void __fastcall HookedCharFernglasOnEnd(void* scriptElem, void* /*edx*/) {
    CallbackScope scope;
    if (scope.active) {
        const void* const ch = SafeResolveScriptCharOwnerSeh(scriptElem);
        if (ch) {
            uint32_t charId = 0u;
            if (SafeReadU32Seh(ch, kObjIdOffset, charId)) {
                g_tracker->OnPlayerCharFernglasEnd(charId, GetTickCount64());
            }
        }
    }
    CharScriptVoidFn orig = g_origCharFernglasOnEnd.load(std::memory_order_acquire);
    if (orig) {
        orig(scriptElem);
    }
}

void __fastcall HookedCharPickUpObject(void* ch, void* /*edx*/, void* obj) {
    CallbackScope scope;
    uint32_t objClass = 0u;
    uint32_t objId = 0u;
    const bool isMine =
        obj != nullptr &&
        SafeReadU32Seh(obj, kObjClassTypeOffset, objClass) &&
        objClass == kAchObjClassMine &&
        SafeReadU32Seh(obj, kObjIdOffset, objId);

    const void* const localPlayer = SafeGetLocalPlayerSeh();
    const bool isPlayerChar = (ch != nullptr && IsPartyObjectOwnedByPlayer(ch, localPlayer));
    const bool isOwnMine = (isMine && IsPartyObjectOwnedByPlayer(obj, localPlayer));
    const bool isSapper = (isMine && isPlayerChar && SafeCharHasSkillSeh(ch, kRpgSkillDemolition));
    const bool wasCharAlive = (ch != nullptr && !SafeCallIsDestroyedSeh(ch));

    CharPickUpObjectFn orig = g_origCharPickUpObject.load(std::memory_order_acquire);
    if (orig) {
        orig(ch, obj);
    }

    // Count only when a player sapper (DEMOLITION skill == 1) actually lifted an enemy/world mine
    // off the ground (confirmed via clean ObjectLibrary query: not a non-sapper explosion,
    // not an own mine, not a full-inventory no-op, and fail-closed on ObjectLibrary read error).
    bool mineStillActive = true;
    if (scope.active && isMine && !isOwnMine && isPlayerChar && isSapper &&
        wasCharAlive && !SafeCallIsDestroyedSeh(ch) &&
        SafeQueryObjectActiveInLibrarySeh(objId, mineStillActive) && !mineStillActive) {
        g_tracker->OnPlayerCharDisarmedMine(objId, IsSafeSinglePlayerSession());
    }
}

void __fastcall HookedRpgCharUseItem(void* rpgChar, void* /*edx*/, uint32_t itemType) {
    CallbackScope scope;
    uint32_t prevFlyMs = 0u;
    if (rpgChar && itemType == 5u) {
        SafeReadU32Seh(rpgChar, kCharRpgFlyTimerOffset, prevFlyMs);
    }
    RpgCharUseItemFn orig = g_origRpgCharUseItem.load(std::memory_order_acquire);
    if (orig) {
        orig(rpgChar, itemType);
    }
    if (itemType == 5u && scope.active) {
        const uint32_t charId = SafeFindCharIdForRpgCharSeh(rpgChar);
        if (charId != 0u) {
            g_tracker->OnPlayerCharUsedFly(charId, prevFlyMs);
        }
        if (prevFlyMs == 0u) {
            BW_LOG_INFO("Achievements: Fly stimulant activated (charId=%u).", charId);
        }
    }
}

// ---------------------------------------------------------------------------
// Save/Load Sidecar & Mission Lifecycle Observers
// ---------------------------------------------------------------------------

void OnMissionSavedAchievements(const std::string& savePath, const std::wstring& exeDir) {
    CallbackScope scope;
    if (!scope.active) {
        return;
    }
    const std::wstring fullSavePath = ResolveSaveFilePathW(savePath, exeDir);
    if (fullSavePath.empty()) {
        return;
    }
    uint64_t fileSize = 0u;
    uint64_t fileMtime = 0u;
    if (!QueryFileFingerprint(fullSavePath, fileSize, fileMtime)) {
        return;
    }
    const AchievementRunSidecar sc = g_tracker->BuildSidecarSnapshot(fileSize, fileMtime);
    const std::wstring sidecarPath = BuildAchievementSidecarPathW(fullSavePath);
    if (!WriteAchievementSidecarFile(sidecarPath, sc)) {
        BW_LOG_WARN("Achievements: failed to write sidecar '%s'.", WidePathToUtf8(sidecarPath).c_str());
    }
}

void OnMissionLoadedAchievements(const std::string& loadPath, bool isSavegame, const std::wstring& exeDir) {
    CallbackScope scope;
    if (!scope.active) {
        return;
    }
    if (!isSavegame) {
        g_tracker->OnMissionStartedFresh(loadPath);
        g_lastTigerPollMs.store(0u, std::memory_order_release);
        BW_LOG_INFO("Achievements: fresh mission loaded '%s' (tainted=%d).",
            g_tracker->ActiveMissionLeaf().c_str(),
            g_tracker->IsRunTainted() ? 1 : 0);
        return;
    }

    const std::wstring fullSavePath = ResolveSaveFilePathW(loadPath, exeDir);
    AchievementRunSidecar sidecar{};
    bool hasValidSidecar = false;
    bool sidecarTampered = false;
    if (!fullSavePath.empty()) {
        const std::wstring sidecarPath = BuildAchievementSidecarPathW(fullSavePath);
        const DWORD sidecarAttr = GetFileAttributesW(sidecarPath.c_str());
        const bool sidecarExists = (sidecarAttr != INVALID_FILE_ATTRIBUTES && (sidecarAttr & FILE_ATTRIBUTE_DIRECTORY) == 0u);
        if (sidecarExists) {
            if (ReadAchievementSidecarFile(sidecarPath, sidecar)) {
                uint64_t actualSize = 0u;
                uint64_t actualMtime = 0u;
                if (QueryFileFingerprint(fullSavePath, actualSize, actualMtime) &&
                    VerifySidecarFingerprint(sidecar, actualSize, actualMtime)) {
                    hasValidSidecar = true;
                } else {
                    sidecarTampered = true;
                    BW_LOG_WARN(
                        "Achievements: sidecar fingerprint mismatch for '%s'; fail-closed taint.",
                        WidePathToUtf8(sidecarPath).c_str()
                    );
                }
            } else {
                sidecarTampered = true;
                BW_LOG_WARN(
                    "Achievements: corrupt sidecar '%s'; fail-closed taint.",
                    WidePathToUtf8(sidecarPath).c_str()
                );
            }
        }
    }

    if (!hasValidSidecar && !sidecarTampered) {
        BW_LOG_WARN(
            "Achievements: missing sidecar for save '%s'; fail-closed taint.",
            WidePathToUtf8(fullSavePath).c_str()
        );
    }

    // Never reuse a stale previous ActiveMissionLeaf() as fallback when a save lacks a valid sidecar.
    g_tracker->OnMissionLoadedFromSave(
        "",
        hasValidSidecar ? &sidecar : nullptr,
        sidecarTampered
    );
    g_lastTigerPollMs.store(0u, std::memory_order_release);
}

void OnMissionLifecycleChangedAchievements(void* previousMission, void* currentMission) {
    CallbackScope scope;
    if (!scope.active) {
        return;
    }
    if (previousMission != nullptr && currentMission == nullptr) {
        g_tracker->OnMissionEnded();
    }
}

void OnPreWorldGeometryEndAchievements(dx7_bridge::SceneMode mode) noexcept {
    CallbackScope scope;
    if (!scope.active || mode != dx7_bridge::SceneMode::Mission) {
        return;
    }
    if (g_tracker->ActiveMissionLeaf() != "mission_7") {
        return;
    }
    const uint64_t nowMs = GetTickCount64();
    const uint64_t lastMs = g_lastTigerPollMs.load(std::memory_order_acquire);
    if (lastMs != 0u && (nowMs - lastMs) < kTigerPollIntervalMs) {
        return;
    }
    g_lastTigerPollMs.store(nowMs, std::memory_order_release);

    if (g_backend && g_backend->IsUnlocked(AchievementId::MissM7LastTiger)) {
        return;
    }
    if (SafeCheckTigerVisibleToPlayerSeh()) {
        g_tracker->OnTigerSpottedByPlayer(IsSafeSinglePlayerSession());
    }
}

} // namespace

bool InstallAchievementsPatch(const Config& cfg) {
    if (!cfg.enabled) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    g_backend = std::make_unique<LocalJsonAchievementBackend>(ResolveDefaultAchievementsPathW());
    g_backend->Load();
    g_tracker = std::make_unique<AchievementTrackerCore>(g_backend.get(), &PushAchievementToastToDdraw);

    void* const exeBase = GetModuleHandleW(nullptr);

    // Resolve g_objectLibrary and g_playerLibrary slots (same AoBs used by Stage 4C LootHighlight).
    if (const auto objSlotSite = ScanModuleSectionUnique(exeBase, sig::kObjectLibrarySlot.section, sig::kObjectLibrarySlot.pattern)) {
        uint32_t slotVa = 0u;
        std::memcpy(&slotVa, reinterpret_cast<const uint8_t*>(*objSlotSite) + sig::kObjectLibrarySlotImmOffset, sizeof(slotVa));
        g_objectLibrarySlotAddr.store(slotVa, std::memory_order_release);
    }
    if (const auto playerSlotSite = ScanModuleSectionUnique(exeBase, sig::kPlayerLibrarySlot.section, sig::kPlayerLibrarySlot.pattern)) {
        uint32_t slotVa = 0u;
        std::memcpy(&slotVa, reinterpret_cast<const uint8_t*>(*playerSlotSite) + sig::kPlayerLibrarySlotDispOffset, sizeof(slotVa));
        g_playerLibrarySlotAddr.store(slotVa, std::memory_order_release);
    }

    auto installOne = [exeBase](const sig::SignatureSpec& spec, void* detour, void*& targetSlot, auto& origAtomic) -> bool {
        const auto addr = ScanModuleSectionUnique(exeBase, spec.section, spec.pattern);
        if (!addr) {
            BW_LOG_WARN("Achievements: signature not found for %s.", spec.name);
            return false;
        }
        void* const target = reinterpret_cast<void*>(*addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_WARN("Achievements: MH_CreateHook(%s) failed: %d", spec.name, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);
        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_WARN("Achievements: MH_EnableHook(%s) failed: %d", spec.name, static_cast<int>(enableSt));
            MH_RemoveHook(target);
            targetSlot = nullptr;
            origAtomic.store(nullptr, std::memory_order_release);
            return false;
        }
        return true;
    };

    int hookedCount = 0;
    hookedCount += installOne(sig::kAchApplyDamage, reinterpret_cast<void*>(&HookedApplyDamage), g_applyDamageTarget, g_origApplyDamage) ? 1 : 0;
    hookedCount += installOne(sig::kAchApplyWeaponDamage, reinterpret_cast<void*>(&HookedApplyWeaponDamage), g_applyWeaponDamageTarget, g_origApplyWeaponDamage) ? 1 : 0;
    hookedCount += installOne(sig::kAchFlameConeDmg, reinterpret_cast<void*>(&HookedFlameConeDmg), g_flameConeDmgTarget, g_origFlameConeDmg) ? 1 : 0;
    hookedCount += installOne(sig::kAchAreaSplashDmg, reinterpret_cast<void*>(&HookedAreaSplashDmg), g_areaSplashDmgTarget, g_origAreaSplashDmg) ? 1 : 0;
    hookedCount += installOne(sig::kAchDialogStart, reinterpret_cast<void*>(&HookedDialogStart), g_dialogStartTarget, g_origDialogStart) ? 1 : 0;
    hookedCount += installOne(sig::kAchSetMissionExtro, reinterpret_cast<void*>(&HookedSetMissionExtro), g_setMissionExtroTarget, g_origSetMissionExtro) ? 1 : 0;
    hookedCount += installOne(sig::kAchMissionStateExecute, reinterpret_cast<void*>(&HookedMissionStateExec), g_missionStateExecTarget, g_origMissionStateExec) ? 1 : 0;
    hookedCount += installOne(sig::kAchMissionConsoleDispatch, reinterpret_cast<void*>(&HookedMissionConsoleDispatch), g_missionConsoleTarget, g_origMissionConsole) ? 1 : 0;
    hookedCount += installOne(sig::kAchBunkerConsoleDispatch, reinterpret_cast<void*>(&HookedBunkerConsoleDispatch), g_bunkerConsoleTarget, g_origBunkerConsole) ? 1 : 0;
    hookedCount += installOne(sig::kAchUnitSetPlayer, reinterpret_cast<void*>(&HookedUnitSetPlayer), g_unitSetPlayerTarget, g_origUnitSetPlayer) ? 1 : 0;
    hookedCount += installOne(sig::kAchUnitThrowSmoke, reinterpret_cast<void*>(&HookedUnitThrowSmoke), g_unitThrowSmokeTarget, g_origUnitThrowSmoke) ? 1 : 0;
    hookedCount += installOne(sig::kAchCharClimbOnStart, reinterpret_cast<void*>(&HookedCharClimbOnStart), g_charClimbOnStartTarget, g_origCharClimbOnStart) ? 1 : 0;
    hookedCount += installOne(sig::kAchCharFernglasOnStart, reinterpret_cast<void*>(&HookedCharFernglasOnStart), g_charFernglasOnStartTarget, g_origCharFernglasOnStart) ? 1 : 0;
    hookedCount += installOne(sig::kAchCharFernglasOnEnd, reinterpret_cast<void*>(&HookedCharFernglasOnEnd), g_charFernglasOnEndTarget, g_origCharFernglasOnEnd) ? 1 : 0;
    hookedCount += installOne(sig::kAchCharPickUpObject, reinterpret_cast<void*>(&HookedCharPickUpObject), g_charPickUpObjectTarget, g_origCharPickUpObject) ? 1 : 0;
    hookedCount += installOne(sig::kAchRpgCharUseItem, reinterpret_cast<void*>(&HookedRpgCharUseItem), g_rpgCharUseItemTarget, g_origRpgCharUseItem) ? 1 : 0;
    hookedCount += installOne(sig::kAchTimeBombExplode, reinterpret_cast<void*>(&HookedTimeBombExplode), g_timeBombExplodeTarget, g_origTimeBombExplode) ? 1 : 0;

    RegisterMissionSaveLoadObserver(&OnMissionSavedAchievements, &OnMissionLoadedAchievements);
    RegisterMissionLifecycleCallback(&OnMissionLifecycleChangedAchievements);
    RegisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndAchievements);

    BW_LOG_INFO(
        "Achievements: active (%d/17 hooks installed, unlocked=%u/%u, store='%s').",
        hookedCount,
        g_backend->GetUnlockedCount(),
        kAchievementCount,
        WidePathToUtf8(g_backend->StoragePath()).c_str()
    );
    return hookedCount > 0;
}

bool UninstallAchievementsPatch() {
    if (!g_installed.exchange(false)) {
        return true;
    }

    UnregisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndAchievements);
    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChangedAchievements);
    UnregisterMissionSaveLoadObserver(&OnMissionSavedAchievements, &OnMissionLoadedAchievements);

    // Phase 1: disable all hooks so no new threads enter our detours while trampolines remain valid.
    auto disableOne = [](void* targetSlot) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
        }
    };

    disableOne(g_timeBombExplodeTarget);
    disableOne(g_rpgCharUseItemTarget);
    disableOne(g_charPickUpObjectTarget);
    disableOne(g_charFernglasOnEndTarget);
    disableOne(g_charFernglasOnStartTarget);
    disableOne(g_charClimbOnStartTarget);
    disableOne(g_unitThrowSmokeTarget);
    disableOne(g_unitSetPlayerTarget);
    disableOne(g_bunkerConsoleTarget);
    disableOne(g_missionConsoleTarget);
    disableOne(g_missionStateExecTarget);
    disableOne(g_setMissionExtroTarget);
    disableOne(g_dialogStartTarget);
    disableOne(g_areaSplashDmgTarget);
    disableOne(g_flameConeDmgTarget);
    disableOne(g_applyWeaponDamageTarget);
    disableOne(g_applyDamageTarget);

    // Phase 2: wait for all in-flight detours/callbacks to unwind before removing trampolines or freeing state.
    for (int waitIter = 0; waitIter < 200 && g_inFlightCallbacks.load(std::memory_order_acquire) > 0; ++waitIter) {
        Sleep(1);
    }

    const bool drained = (g_inFlightCallbacks.load(std::memory_order_acquire) == 0);
    if (drained) {
        auto removeOne = [](void*& targetSlot, auto& origAtomic) {
            if (targetSlot) {
                MH_RemoveHook(targetSlot);
                targetSlot = nullptr;
            }
            origAtomic.store(nullptr, std::memory_order_release);
        };

        removeOne(g_timeBombExplodeTarget, g_origTimeBombExplode);
        removeOne(g_rpgCharUseItemTarget, g_origRpgCharUseItem);
        removeOne(g_charPickUpObjectTarget, g_origCharPickUpObject);
        removeOne(g_charFernglasOnEndTarget, g_origCharFernglasOnEnd);
        removeOne(g_charFernglasOnStartTarget, g_origCharFernglasOnStart);
        removeOne(g_charClimbOnStartTarget, g_origCharClimbOnStart);
        removeOne(g_unitThrowSmokeTarget, g_origUnitThrowSmoke);
        removeOne(g_unitSetPlayerTarget, g_origUnitSetPlayer);
        removeOne(g_bunkerConsoleTarget, g_origBunkerConsole);
        removeOne(g_missionConsoleTarget, g_origMissionConsole);
        removeOne(g_missionStateExecTarget, g_origMissionStateExec);
        removeOne(g_setMissionExtroTarget, g_origSetMissionExtro);
        removeOne(g_dialogStartTarget, g_origDialogStart);
        removeOne(g_areaSplashDmgTarget, g_origAreaSplashDmg);
        removeOne(g_flameConeDmgTarget, g_origFlameConeDmg);
        removeOne(g_applyWeaponDamageTarget, g_origApplyWeaponDamage);
        removeOne(g_applyDamageTarget, g_origApplyDamage);

        g_tracker.reset();
        g_backend.reset();
    } else {
        BW_LOG_WARN("Achievements: %d in-flight callback(s) did not drain; keeping trampolines alive until process exit.",
            g_inFlightCallbacks.load(std::memory_order_acquire));
    }
    g_objectLibrarySlotAddr.store(0u, std::memory_order_release);
    g_playerLibrarySlotAddr.store(0u, std::memory_order_release);
    return drained;
}

} // namespace bw
