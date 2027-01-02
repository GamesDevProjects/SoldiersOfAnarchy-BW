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
#include <intrin.h>
#include <windows.h>

#pragma intrinsic(_ReturnAddress)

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
    nonPlayerMineIds_.clear();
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
    nonPlayerMineIds_.clear();
    defusedMineIds_.clear();
    hijackCandidateUnitIds_.clear();

    if (sidecar != nullptr && !sidecarTampered) {
        activeMissionLeaf_ = !sidecar->missionLeaf.empty()
            ? NormalizeMissionLeaf(sidecar->missionLeaf)
            : NormalizeMissionLeaf(fallbackMissionLeaf);
        runTainted_ = sidecar->tainted;
        m4DecidedSide_ = sidecar->m4DecidedSide;
        m8aAlarmRaised_ = sidecar->m8aAlarmRaised;
        for (uint32_t id : sidecar->playerPlacedMineIds) {
            playerPlacedMineIds_.insert(id);
        }
        for (uint32_t id : sidecar->nonPlayerMineIds) {
            if (playerPlacedMineIds_.count(id) == 0u) {
                nonPlayerMineIds_.insert(id);
            }
        }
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
    nonPlayerMineIds_.clear();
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
    sc.playerPlacedMineIds.assign(playerPlacedMineIds_.begin(), playerPlacedMineIds_.end());
    std::sort(sc.playerPlacedMineIds.begin(), sc.playerPlacedMineIds.end());
    sc.nonPlayerMineIds.assign(nonPlayerMineIds_.begin(), nonPlayerMineIds_.end());
    std::sort(sc.nonPlayerMineIds.begin(), sc.nonPlayerMineIds.end());
    sc.defusedMineIds.assign(defusedMineIds_.begin(), defusedMineIds_.end());
    std::sort(sc.defusedMineIds.begin(), sc.defusedMineIds.end());
    sc.hijackCandidateUnitIds.assign(hijackCandidateUnitIds_.begin(), hijackCandidateUnitIds_.end());
    std::sort(sc.hijackCandidateUnitIds.begin(), sc.hijackCandidateUnitIds.end());
    return sc;
}

void AchievementTrackerCore::SetAntiCheatHooksInstalled(bool installed) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    antiCheatHooksInstalled_ = installed;
}

bool AchievementTrackerCore::AreAntiCheatHooksInstalled() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return antiCheatHooksInstalled_;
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
    return backend_ != nullptr &&
           isSafeSp &&
           antiCheatHooksInstalled_ &&
           !runTainted_ &&
           IsOfficialCampaignOrTutorialLeaf(activeMissionLeaf_);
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
    if (activeFernglasChars_.erase(charObjectId) > 0u) {
        lastFernglasEndMs_ = nowMs;
    }
}

void AchievementTrackerCore::OnPlayerUnitDamagedByEnemy(uint32_t unitObjectId, uint64_t nowMs) {
    if (unitObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    unitLastEnemyHitMs_[unitObjectId] = nowMs;
}

void AchievementTrackerCore::OnPlayerUnitThrewSmoke(
    uint32_t unitObjectId,
    uint64_t nowMs,
    bool isSafeSp
) {
    if (unitObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!CanAwardGeneral(isSafeSp)) {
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
    nonPlayerMineIds_.erase(mineObjectId);
    playerPlacedMineIds_.insert(mineObjectId);
}

void AchievementTrackerCore::OnNonPlayerMineTouchedByFailedPickup(uint32_t mineObjectId) {
    if (mineObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (playerPlacedMineIds_.count(mineObjectId) == 0u) {
        nonPlayerMineIds_.insert(mineObjectId);
    }
}

bool AchievementTrackerCore::IsPlayerPlacedMine(uint32_t mineObjectId) const noexcept {
    if (mineObjectId == 0u) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return playerPlacedMineIds_.count(mineObjectId) != 0u;
}

bool AchievementTrackerCore::IsNonPlayerMine(uint32_t mineObjectId) const noexcept {
    if (mineObjectId == 0u) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return nonPlayerMineIds_.count(mineObjectId) != 0u;
}

void AchievementTrackerCore::OnPlayerCharDisarmedMine(uint32_t mineObjectId, bool isSafeSp) {
    if (mineObjectId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!CanAwardGeneral(isSafeSp)) {
        return;
    }
    if (!IsOfficialCampaignLeaf(activeMissionLeaf_)) {
        return;
    }
    if (playerPlacedMineIds_.count(mineObjectId) != 0u) {
        return;
    }
    if (!defusedMineIds_.insert(mineObjectId).second) {
        return;
    }
    nonPlayerMineIds_.erase(mineObjectId);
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
        IsOfficialCampaignLeaf(activeMissionLeaf_) &&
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
constexpr size_t kUnitCrewListOffset      = kAchUnitCrewListOffset; // 0x430 (verified RU 0x7241B2 / EN 0x7241F2)
constexpr size_t kUnitPassListOffset      = kAchUnitPassListOffset; // 0x43C
constexpr size_t kDialogLibActiveIdxOff   = 0x04u;
constexpr size_t kDialogLibVecBeginOff    = 0x10u;
constexpr size_t kDialogLibVecEndOff      = 0x14u;
constexpr size_t kDialogEntryStride       = 0x44u;
constexpr size_t kDialogEntryNameOff      = 0x04u;
constexpr size_t kEventExtroNumberOff     = 0x20u;
constexpr size_t kEventMissionStateOff    = 0x20u;
constexpr size_t kVfuncIsDestroyedSlot    = 0x1A0u / sizeof(void*);
constexpr uint32_t kTigerPollIntervalMs   = 500u;

using ApplyDamageFn = void(__thiscall*)(void* self, RetailDamageInfoPod dmg);
using ApplyWeaponDamageFn = void(__thiscall*)(void* victim, const void* ammoDataset, const void* damageSource);
using FlameConeDmgFn = void(__cdecl*)(
    void* p0, void* p1, void* p2, float f3, float f4, float f5, float f6, void* p7, void* p8
);
using AreaSplashDmgFn = void(__cdecl*)(
    float x, float y, float z, float radius,
    float charHp, float objHp, float armDmg, float pen,
    void* source, void* excludeObj
);
using DialogStartFn = HRESULT(__thiscall*)(void* dialogLib, uint32_t dialogId);
using SetMissionExtroFn = HRESULT(__thiscall*)(void* eventObj);
using MissionStateExecFn = HRESULT(__thiscall*)(void* eventObj);
using MissionConsoleDispatchFn = void(__thiscall*)(void* mission, uint32_t cmdId, Msvc6StringByVal argStr);
using BunkerConsoleDispatchFn = uint8_t(__thiscall*)(void* bunker, uint32_t cmdId, Msvc6StringByVal argStr);
using UnitSetPlayerFn = void(__thiscall*)(void* unit, void* newPlayer);
using UnitThrowSmokeFn = void(__thiscall*)(void* unit, uint32_t arg1, uint32_t arg2);
using UnitFindSmokeWeaponFn = void*(__thiscall*)(void* unit);
using CharScriptVoidFn = void(__thiscall*)(void* scriptElem);
using CharPickUpObjectFn = void(__thiscall*)(void* ch, void* obj);
using RpgCharUseItemFn = void(__thiscall*)(void* rpgChar, uint32_t itemType);
using BasicObjSetDamageSourceFn = void(__thiscall*)(void* obj, void* ownerObj);
using MineVoidFn = void(__thiscall*)(void* mine);
using TimeBombExplodeFn = void(__thiscall*)(void* timeBomb);

std::atomic<bool> g_installed{false};
std::atomic<int32_t> g_inFlightCallbacks{0};
std::atomic<uintptr_t> g_objectLibrarySlotAddr{0u};
std::atomic<uintptr_t> g_playerLibrarySlotAddr{0u};
std::atomic<uintptr_t> g_missionExtroContextSlotAddr{0u};
std::atomic<DiplomacyLowerBoundFn> g_diplomacyLowerBoundFn{nullptr};
std::atomic<UnitFindSmokeWeaponFn> g_unitFindSmokeWeaponFn{nullptr};
AreaSplashCallerSites g_areaSplashSites{};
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

thread_local ThreadDamageContext t_dmgCtx{};
thread_local GrenadeWaveCoordinator t_grenadeWaveCoord{};
thread_local bool t_inPickUpObject = false;

uint32_t NextSplashWaveId() noexcept {
    uint32_t id = g_nextSplashWaveId.fetch_add(1u, std::memory_order_relaxed);
    if (id == 0u) {
        id = g_nextSplashWaveId.fetch_add(1u, std::memory_order_relaxed);
    }
    return id;
}

struct ScopedPickUpFlag {
    bool prev = false;
    ScopedPickUpFlag() noexcept : prev(t_inPickUpObject) {
        t_inPickUpObject = true;
    }
    ~ScopedPickUpFlag() noexcept {
        t_inPickUpObject = prev;
    }
    ScopedPickUpFlag(const ScopedPickUpFlag&) = delete;
    ScopedPickUpFlag& operator=(const ScopedPickUpFlag&) = delete;
};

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
void* g_basicObjSetDamageSourceTarget = nullptr;
void* g_mineCheckTriggerTarget = nullptr;
void* g_mineExplodeTarget = nullptr;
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
std::atomic<BasicObjSetDamageSourceFn> g_origBasicObjSetDamageSource{nullptr};
std::atomic<MineVoidFn> g_origMineCheckTrigger{nullptr};
std::atomic<MineVoidFn> g_origMineExplode{nullptr};
std::atomic<TimeBombExplodeFn> g_origTimeBombExplode{nullptr};

bool SafeReadU8Seh(const void* base, size_t offset, uint8_t& out) noexcept {
    if (!base) return false;
    __try {
        std::memcpy(&out, static_cast<const uint8_t*>(base) + offset, sizeof(out));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadU32Seh(const void* base, size_t offset, uint32_t& out) noexcept {
    if (!base) return false;
    __try {
        std::memcpy(&out, static_cast<const uint8_t*>(base) + offset, sizeof(out));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadI32Seh(const void* base, size_t offset, int32_t& out) noexcept {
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

const void* SafeCallDiplomacyLowerBoundSeh(
    DiplomacyLowerBoundFn fn,
    const void* mapThis,
    const uint32_t* keyPtr
) noexcept {
    if (!fn || !mapThis || !keyPtr) return nullptr;
    __try {
        return fn(mapThis, keyPtr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool SafeUnitHasReadySmokeWeaponSeh(void* unit) noexcept {
    UnitFindSmokeWeaponFn fn = g_unitFindSmokeWeaponFn.load(std::memory_order_acquire);
    if (!fn || !unit) {
        return false;
    }
    __try {
        return fn(unit) != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const void* SafeReadMissionExtroContextSeh() noexcept {
    const uintptr_t slotAddr = g_missionExtroContextSlotAddr.load(std::memory_order_acquire);
    if (slotAddr == 0u) {
        return nullptr;
    }
    __try {
        return *reinterpret_cast<const void* const*>(slotAddr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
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

bool IsPlayerHostileToLocalPlayer(const void* targetPlayer, const void* localPlayer) noexcept {
    return IsPlayerHostileToLocalPlayerWithLookup(
        targetPlayer,
        localPlayer,
        g_diplomacyLowerBoundFn.load(std::memory_order_acquire)
    );
}

bool IsPartyObjectHostileToPlayer(const void* obj, const void* localPlayer) noexcept {
    return IsPartyObjectHostileToPlayerWithLookup(
        obj,
        localPlayer,
        g_diplomacyLowerBoundFn.load(std::memory_order_acquire)
    );
}

uint32_t ReadCharFlyTimerMs(const void* charObj) noexcept {
    if (!charObj) return 0u;
    const void* rpgChar = nullptr;
    if (!SafeReadPtrSeh(charObj, kCharRpgOffset, rpgChar) || !rpgChar) {
        return 0u;
    }
    int32_t rawTimerMs = 0;
    if (!SafeReadI32Seh(rpgChar, kCharRpgFlyTimerOffset, rawTimerMs)) {
        return 0u;
    }
    return NormalizeSignedFlyTimerMs(rawTimerMs);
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

// Reads active CY2KKIObjectLibrary* from the AoB-resolved global slot.
const void* SafeGetObjectLibrarySeh() noexcept {
    const uintptr_t objLibSlot = g_objectLibrarySlotAddr.load(std::memory_order_acquire);
    if (objLibSlot == 0u) {
        return nullptr;
    }
    __try {
        return *reinterpret_cast<const void* const*>(objLibSlot);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// Queries ObjectLibrary's item vector (+0x6C/+0x70) for `targetObjId`. Returns true iff read cleanly
// (`outActive` then reports whether the object is still active & non-destroyed); returns false on read/SEH failure.
bool SafeQueryObjectActiveInObjLibSeh(const void* objLib, uint32_t targetObjId, bool& outActive) noexcept {
    outActive = true;
    if (!objLib || targetObjId == 0u) {
        return false;
    }
    __try {
        const auto* const libBytes = static_cast<const uint8_t*>(objLib);
        uintptr_t beginAddr = 0u;
        uintptr_t endAddr = 0u;
        std::memcpy(&beginAddr, libBytes + kAchObjLibItemsVecBeginOffset, sizeof(beginAddr));
        std::memcpy(&endAddr, libBytes + kAchObjLibItemsVecEndOffset, sizeof(endAddr));
        if (beginAddr == 0u || endAddr < beginAddr || ((endAddr - beginAddr) % sizeof(void*)) != 0u) {
            return false;
        }
        const size_t count = (endAddr - beginAddr) / sizeof(void*);
        if (count > kMaxObjectLibraryEntries) {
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

// Queries ObjectLibrary's deferred-delete list ([objLib + 0x60], [node + 0x0C] == objPtr, populated by 0x5AAEE0).
bool SafeIsObjectQueuedForDeleteInObjLibSeh(const void* objLib, const void* targetObj, bool& outQueued) noexcept {
    outQueued = false;
    if (!objLib || !targetObj) {
        return false;
    }
    __try {
        const auto* const libBytes = static_cast<const uint8_t*>(objLib);
        const uint8_t* head = nullptr;
        std::memcpy(&head, libBytes + kAchObjLibDeleteQueueHeadOffset, sizeof(head));
        if (!head) {
            return false;
        }
        const uint8_t* node = nullptr;
        std::memcpy(&node, head, sizeof(node));
        for (size_t step = 0u; node != nullptr && node != head && step < kMaxObjectLibraryEntries; ++step) {
            const void* queuedObj = nullptr;
            std::memcpy(&queuedObj, node + 0x0Cu, sizeof(queuedObj));
            if (queuedObj == targetObj) {
                outQueued = true;
                return true;
            }
            std::memcpy(&node, node, sizeof(node));
        }
        outQueued = false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outQueued = false;
        return false;
    }
}

// Inner per-offset SEH helper so an invalid sentinel (e.g. 0xFFFFFFFF at +0x10) never aborts remaining probes.
const void* SafeProbeScriptCharCandidateSeh(const void* scriptElem, size_t offset) noexcept {
    const void* rawPtr = nullptr;
    if (!SafeReadPtrSeh(scriptElem, offset, rawPtr) || !rawPtr) {
        return nullptr;
    }
    const uintptr_t addr = reinterpret_cast<uintptr_t>(rawPtr);
    if (addr < 0x10000u || addr >= 0xFFFF0000u) {
        return nullptr;
    }
    const auto* raw = static_cast<const uint8_t*>(rawPtr);

    // Prefer adjusted subobject ptr (raw - 0x14 pattern seen at 0x58D591 / CY2KKISkriptElement::GetOwner 0x6A4BD0).
    const uint8_t* adj = raw - 0x14u;
    uint32_t ct = 0u;
    if (SafeReadU32Seh(adj, kObjClassTypeOffset, ct) && ct == kAchObjClassChar) {
        return adj;
    }
    // Fallback: direct CY2KKIChar*.
    if (SafeReadU32Seh(raw, kObjClassTypeOffset, ct) && ct == kAchObjClassChar) {
        return raw;
    }
    return nullptr;
}

// Extracts owner CY2KKIChar* from a CY2KKISkriptElement_Char_* object.
// Verified in CY2KKISkriptElement::GetOwner (0x6A4BD0): reads [elem + 0x0C] first, then adjusts -0x14.
const void* SafeResolveScriptCharOwnerSeh(const void* scriptElem) noexcept {
    if (!scriptElem) return nullptr;
    static constexpr size_t kOffsets[] = {0x0Cu, 0x10u, 0x14u, 0x18u, 0x20u};
    for (size_t off : kOffsets) {
        if (const void* owner = SafeProbeScriptCharCandidateSeh(scriptElem, off)) {
            return owner;
        }
    }
    return nullptr;
}

// Scans ObjectLibrary's Units vector (+0x88/+0x8C, classes 0x00 and 0x0D per 0x5AA570/0x5AA5A6)
// BEFORE ApplyDamage runs for an intact hostile CY2KKIUnit holding `ch` in its crew/passenger lists (+0x430 / +0x43C).
HostileCrewVehicleSnapshot SafeFindIntactHostileVehicleHoldingCharInObjLibSeh(
    const void* objLib,
    const void* ch,
    const void* localPlayer,
    DiplomacyLowerBoundFn lowerBoundFn
) noexcept {
    HostileCrewVehicleSnapshot snap{};
    if (!objLib || !ch || !localPlayer) {
        return snap;
    }
    __try {
        const auto* const libBytes = static_cast<const uint8_t*>(objLib);
        uintptr_t beginAddr = 0u;
        uintptr_t endAddr = 0u;
        std::memcpy(&beginAddr, libBytes + kAchObjLibUnitsVecBeginOffset, sizeof(beginAddr));
        std::memcpy(&endAddr, libBytes + kAchObjLibUnitsVecEndOffset, sizeof(endAddr));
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
            if (!IsPartyObjectHostileToPlayerWithLookup(obj, localPlayer, lowerBoundFn)) continue;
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

HostileCrewVehicleSnapshot SafeFindIntactHostileVehicleHoldingCharSeh(
    const void* ch,
    const void* localPlayer
) noexcept {
    return SafeFindIntactHostileVehicleHoldingCharInObjLibSeh(
        SafeGetObjectLibrarySeh(),
        ch,
        localPlayer,
        g_diplomacyLowerBoundFn.load(std::memory_order_acquire)
    );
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

// Resolves owning player CY2KKIChar objectId for a CY2KKIRpgChar* by scanning ObjectLibrary's Chars list
// ([objLib + 0x30] sentinel head, [node + 0x00] = _Next, [node + 0x08] = CY2KKIChar*, verified 0x5AA5C5 / 0x5AB768).
uint32_t SafeFindPlayerCharIdForRpgCharInObjLibSeh(
    const void* objLib,
    const void* rpgChar,
    const void* localPlayer
) noexcept {
    if (!objLib || !rpgChar || !localPlayer) {
        return 0u;
    }
    __try {
        const auto* const libBytes = static_cast<const uint8_t*>(objLib);
        const uint8_t* head = nullptr;
        std::memcpy(&head, libBytes + kAchObjLibCharsListHeadOffset, sizeof(head));
        if (!head) {
            return 0u;
        }
        const uint8_t* node = nullptr;
        std::memcpy(&node, head, sizeof(node));
        for (size_t step = 0u; node != nullptr && node != head && step < kMaxObjectLibraryEntries; ++step) {
            const void* obj = nullptr;
            std::memcpy(&obj, node + 0x08u, sizeof(obj));
            if (obj != nullptr) {
                uint32_t cls = 0u;
                std::memcpy(&cls, static_cast<const uint8_t*>(obj) + kObjClassTypeOffset, sizeof(cls));
                if (cls == kAchObjClassChar) {
                    const void* objRpg = nullptr;
                    std::memcpy(&objRpg, static_cast<const uint8_t*>(obj) + kCharRpgOffset, sizeof(objRpg));
                    if (objRpg == rpgChar) {
                        if (!IsPartyObjectOwnedByPlayer(obj, localPlayer)) {
                            return 0u;
                        }
                        uint32_t charId = 0u;
                        std::memcpy(&charId, static_cast<const uint8_t*>(obj) + kObjIdOffset, sizeof(charId));
                        return charId;
                    }
                }
            }
            std::memcpy(&node, node, sizeof(node));
        }
        return 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
}

uint32_t SafeFindPlayerCharIdForRpgCharSeh(const void* rpgChar, const void* localPlayer) noexcept {
    return SafeFindPlayerCharIdForRpgCharInObjLibSeh(SafeGetObjectLibrarySeh(), rpgChar, localPlayer);
}

// Scans ObjectLibrary's all-objects RB-tree ([objLib + 0x1C], _Head at +0x20, [node + 0x10] = CY2KKIBasicObject*)
// for Mission 7's lone ANIM_TIGER (class 3, olbId == 4001) visible to localPlayer.
// Verified in 0x5AA618 / 0x5AE030 / 0x5AE158 / 0x5AE380 / 0x5ADA9F (RU == EN):
// MSVC6 _Tree _Nil sentinel permanently keeps _Left == _Right == nullptr (while _Tree::erase overwrites _Nil->_Parent
// to non-null), every real node keeps non-null _Left and _Right (children or _Nil), and an empty map has _Head->_Left == _Head.
bool SafeCheckTigerVisibleToPlayerInObjLibSeh(const void* objLib, const void* localPlayer) noexcept {
    if (!objLib || !localPlayer) {
        return false;
    }
    __try {
        const auto* const libBytes = static_cast<const uint8_t*>(objLib);
        const uint8_t* head = nullptr;
        std::memcpy(&head, libBytes + kAchObjLibAllObjectsMapHeadOffset, sizeof(head));
        if (!head) {
            return false;
        }
        const uint8_t* headLeft = nullptr;
        std::memcpy(&headLeft, head + 0x00u, sizeof(headLeft));
        if (!headLeft || headLeft == head) {
            return false;
        }
        const uint8_t* root = nullptr;
        std::memcpy(&root, head + 0x04u, sizeof(root));
        if (!root || root == head) {
            return false;
        }

        // Bounded iterative DFS stack (no heap allocations inside __try).
        constexpr size_t kMaxTreeStack = 128u;
        const uint8_t* stack[kMaxTreeStack]{};
        size_t sp = 0u;
        stack[sp++] = root;

        for (size_t visited = 0u; sp > 0u && visited < kMaxObjectLibraryEntries; ++visited) {
            const uint8_t* const node = stack[--sp];
            if (!node || node == head) {
                continue;
            }
            const uint8_t* left = nullptr;
            const uint8_t* right = nullptr;
            std::memcpy(&left, node + 0x00u, sizeof(left));
            std::memcpy(&right, node + 0x08u, sizeof(right));
            if (!left || !right) {
                // MSVC6 _Tree _Nil sentinel has _Left == _Right == nullptr permanently;
                // never dereference [_Nil + 0x10] (uninitialized heap memory).
                continue;
            }

            const void* obj = nullptr;
            std::memcpy(&obj, node + 0x10u, sizeof(obj));
            if (obj != nullptr) {
                const auto* const b = static_cast<const uint8_t*>(obj);
                uint32_t cls = 0u;
                uint32_t olbId = 0u;
                std::memcpy(&cls, b + kObjClassTypeOffset, sizeof(cls));
                std::memcpy(&olbId, b + kObjOlbIdOffset, sizeof(olbId));
                if (cls == kAchObjClassAnim && olbId == kAchOlbAnimTiger) {
                    uint8_t active = 0u;
                    uint8_t visible = 0u;
                    std::memcpy(&active, b + kLootObjActiveFlagOffset, sizeof(active));
                    std::memcpy(&visible, b + kLootObjVisibleFlagOffset, sizeof(visible));
                    if (active != 0u && visible != 0u) {
                        RetailVisibilityList visList{};
                        std::memcpy(&visList, b + kLootObjVisibilityListOffset, sizeof(visList));
                        if (VisibilityListContains(&visList, localPlayer)) {
                            return true;
                        }
                    }
                }
            }

            if (right != head && sp < kMaxTreeStack) {
                stack[sp++] = right;
            }
            if (left != head && sp < kMaxTreeStack) {
                stack[sp++] = left;
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeCheckTigerVisibleToPlayerSeh() noexcept {
    return SafeCheckTigerVisibleToPlayerInObjLibSeh(SafeGetObjectLibrarySeh(), SafeGetLocalPlayerSeh());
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

void __fastcall HookedApplyWeaponDamage(
    void* victim,
    void* /*edx*/,
    const void* ammoDataset,
    const void* damageSource
) {
    CallbackScope scope;
    const uintptr_t callerRetAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    ThreadDamageContext ctx = BuildWeaponDamageContext(ammoDataset, damageSource);
    if (ctx.ammoId == kAchAmmoGrenade && victim != nullptr && damageSource != nullptr) {
        uint32_t victimClass = 0xFFFFFFFFu;
        SafeReadU32Seh(victim, kObjClassTypeOffset, victimClass);
        ctx.splashWaveId = t_grenadeWaveCoord.BeginDirectHit(
            callerRetAddr, g_areaSplashSites, victim, victimClass, ctx.ammoId, damageSource, NextSplashWaveId()
        );
    }
    ScopedThreadDamageContext dmgScope(ctx);

    ApplyWeaponDamageFn orig = g_origApplyWeaponDamage.load(std::memory_order_acquire);
    if (orig) {
        orig(victim, ammoDataset, damageSource);
    }
}

void __cdecl HookedFlameConeDmg(
    void* p0, void* p1, void* p2, float f3, float f4, float f5, float f6, void* p7, void* p8
) {
    CallbackScope scope;
    ThreadDamageContext next{};
    next.inFlameCone = true;
    next.ammoId = kAchAmmoFlamer;
    next.sourcePtr = p7;
    if (p7) {
        const void* ownerObj = nullptr;
        const void* ownerPlayer = nullptr;
        if (SafeReadPtrSeh(p7, kAchDamageSourceOwnerObjOffset, ownerObj)) {
            next.ownerPtr = const_cast<void*>(ownerObj);
        }
        if (SafeReadPtrSeh(p7, kAchDamageSourcePlayerOffset, ownerPlayer)) {
            next.ownerPlayerPtr = const_cast<void*>(ownerPlayer);
        }
    }
    ScopedThreadDamageContext dmgScope(next);

    FlameConeDmgFn orig = g_origFlameConeDmg.load(std::memory_order_acquire);
    if (orig) {
        orig(p0, p1, p2, f3, f4, f5, f6, p7, p8);
    }
}

bool SafeIsTrackedNonPlayerMineObj(const void* obj) noexcept {
    if (!obj || !g_tracker) {
        return false;
    }
    uint32_t objClass = 0u;
    uint32_t objId = 0u;
    if (!SafeReadU32Seh(obj, kObjClassTypeOffset, objClass) ||
        objClass != kAchObjClassMine ||
        !SafeReadU32Seh(obj, kObjIdOffset, objId) ||
        objId == 0u) {
        return false;
    }
    return g_tracker->IsNonPlayerMine(objId);
}

void __cdecl HookedAreaSplashDmg(
    float x, float y, float z, float radius,
    float charHp, float objHp, float armDmg, float pen,
    void* source, void* excludeObj
) {
    CallbackScope scope;
    const uintptr_t callerRetAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    bool isTrackedNonPlayerMine = false;
    if (scope.active &&
        g_areaSplashSites.basicObjDestroyRet != 0u &&
        callerRetAddr == g_areaSplashSites.basicObjDestroyRet) {
        const void* basicObj = excludeObj;
        if (!basicObj && source) {
            const uintptr_t srcAddr = reinterpret_cast<uintptr_t>(source);
            if (srcAddr >= kAchObjDamageSourceOffset + 0x10000u) {
                basicObj = static_cast<const uint8_t*>(source) - kAchObjDamageSourceOffset;
            }
        }
        isTrackedNonPlayerMine = SafeIsTrackedNonPlayerMineObj(basicObj);
    }
    ThreadDamageContext ctx = BuildAreaSplashDamageContext(
        callerRetAddr, g_areaSplashSites, source, excludeObj, 0u, isTrackedNonPlayerMine
    );
    ctx.splashWaveId = t_grenadeWaveCoord.ResolveAreaSplash(
        callerRetAddr, g_areaSplashSites, source, excludeObj, ctx.ammoId, NextSplashWaveId()
    );
    ScopedThreadDamageContext dmgScope(ctx);

    AreaSplashDmgFn orig = g_origAreaSplashDmg.load(std::memory_order_acquire);
    if (orig) {
        orig(x, y, z, radius, charHp, objHp, armDmg, pen, source, excludeObj);
    }
}

void __fastcall HookedMineCheckTrigger(void* mine, void* /*edx*/) {
    CallbackScope scope;
    const bool isTrackedNonPlayerMine = scope.active && SafeIsTrackedNonPlayerMineObj(mine);
    ScopedThreadDamageContext dmgScope(BuildExplosiveDetonationContext(mine, isTrackedNonPlayerMine));

    MineVoidFn orig = g_origMineCheckTrigger.load(std::memory_order_acquire);
    if (orig) {
        orig(mine);
    }
}

void __fastcall HookedMineExplode(void* mine, void* /*edx*/) {
    CallbackScope scope;
    const bool isTrackedNonPlayerMine = scope.active && SafeIsTrackedNonPlayerMineObj(mine);
    ScopedThreadDamageContext dmgScope(BuildExplosiveDetonationContext(mine, isTrackedNonPlayerMine));

    MineVoidFn orig = g_origMineExplode.load(std::memory_order_acquire);
    if (orig) {
        orig(mine);
    }
}

void __fastcall HookedTimeBombExplode(void* timeBomb, void* /*edx*/) {
    CallbackScope scope;
    ScopedThreadDamageContext dmgScope(BuildExplosiveDetonationContext(timeBomb, false));

    TimeBombExplodeFn orig = g_origTimeBombExplode.load(std::memory_order_acquire);
    if (orig) {
        orig(timeBomb);
    }
}

void __fastcall HookedBasicObjSetDamageSource(void* obj, void* /*edx*/, void* ownerObj) {
    CallbackScope scope;
    BasicObjSetDamageSourceFn orig = g_origBasicObjSetDamageSource.load(std::memory_order_acquire);
    if (orig) {
        orig(obj, ownerObj);
    }

    // Track player-planted mines (covers DropEquipment, PlantMine, DropAllEquipment; excludes PickUpObject disarm).
    if (scope.active && !t_inPickUpObject && obj != nullptr && ownerObj != nullptr && IsSafeSinglePlayerSession()) {
        uint32_t objClass = 0u;
        uint32_t objId = 0u;
        if (SafeReadU32Seh(obj, kObjClassTypeOffset, objClass) &&
            objClass == kAchObjClassMine &&
            SafeReadU32Seh(obj, kObjIdOffset, objId) &&
            objId != 0u) {
            const void* const localPlayer = SafeGetLocalPlayerSeh();
            if (IsPartyObjectOwnedByPlayer(ownerObj, localPlayer)) {
                g_tracker->OnPlayerMinePlaced(objId);
            }
        }
    }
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

    // Resolve attacker object & player from thread-local damage context or DamageInfo.words[5] (+0x14 DamageSource*).
    // Respects suppressDamageSourceFallback so non-player mines polluted by a failed PickUpObject never credit player.
    const void* attackerObj = nullptr;
    const void* attackerPlayer = nullptr;
    ResolveEffectiveDamageAttacker(t_dmgCtx, dmg, attackerObj, attackerPlayer);

    // Track enemy hits on player ground vehicles for #6 Smoke Break.
    if ((victimClass == kAchObjClassUnit || victimClass == kAchObjClassAirUnit) &&
        IsPartyObjectOwnedByPlayer(victim, localPlayer)) {
        const bool attackerIsHostile =
            (attackerObj != nullptr && IsPartyObjectHostileToPlayer(attackerObj, localPlayer)) ||
            (attackerPlayer != nullptr && IsPlayerHostileToLocalPlayer(attackerPlayer, localPlayer));
        if (attackerIsHostile) {
            g_tracker->OnPlayerUnitDamagedByEnemy(victimObjId, nowMs);
        }
        return;
    }

    const bool nowDestroyed = SafeCallIsDestroyedSeh(victim);
    if (!nowDestroyed) {
        return;
    }

    const bool attackerIsPlayer =
        (attackerPlayer == localPlayer) ||
        (attackerObj != nullptr && IsPartyObjectOwnedByPlayer(attackerObj, localPlayer));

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
    // Retail CY2KKIEvent_SetMissionExtro::Execute (0x595360) checks [g_mission] and returns S_OK as a no-op if null.
    const void* const missionCtx = SafeReadMissionExtroContextSeh();
    SetMissionExtroFn orig = g_origSetMissionExtro.load(std::memory_order_acquire);
    const HRESULT hr = orig ? orig(eventObj) : E_FAIL;
    if (scope.active && ShouldRecordMissionExtro(missionCtx, static_cast<long>(hr), extroNumber)) {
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
    bool smokeCanExecute = false;
    uint32_t unitObjId = 0u;
    if (scope.active && unit != nullptr && IsSafeSinglePlayerSession()) {
        const void* const localPlayer = SafeGetLocalPlayerSeh();
        if (IsPartyObjectOwnedByPlayer(unit, localPlayer) &&
            !SafeCallIsDestroyedSeh(unit) &&
            SafeReadU32Seh(unit, kObjIdOffset, unitObjId) &&
            SafeUnitHasReadySmokeWeaponSeh(unit)) {
            smokeCanExecute = true;
        }
    }

    UnitThrowSmokeFn orig = g_origUnitThrowSmoke.load(std::memory_order_acquire);
    if (orig) {
        orig(unit, arg1, arg2);
    }

    if (smokeCanExecute && scope.active && IsSafeSinglePlayerSession()) {
        g_tracker->OnPlayerUnitThrewSmoke(unitObjId, GetTickCount64(), true);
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
    if (scope.active && IsSafeSinglePlayerSession()) {
        const void* const ch = SafeResolveScriptCharOwnerSeh(scriptElem);
        const void* const localPlayer = SafeGetLocalPlayerSeh();
        if (ch && IsPartyObjectOwnedByPlayer(ch, localPlayer)) {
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
        SafeReadU32Seh(obj, kObjIdOffset, objId) &&
        objId != 0u;

    const void* const localPlayer = SafeGetLocalPlayerSeh();
    const bool isPlayerChar = (ch != nullptr && IsPartyObjectOwnedByPlayer(ch, localPlayer));
    // CY2KKIMine does not inherit CY2KKIBasicPartyObject (+0x198); planter ownership lives at [mine+0x7C/+0x80].
    // Honor preserved non-player attribution for mines previously left on the ground after a failed full-inventory pickup.
    const bool isOwnMine = (isMine && IsMineOwnedByPlayerForDisarm(obj, objId, localPlayer, scope.active ? g_tracker.get() : nullptr));
    const bool isSapper = (isMine && isPlayerChar && SafeCharHasSkillSeh(ch, kRpgSkillDemolition));
    const bool wasCharAlive = (ch != nullptr && !SafeCallIsDestroyedSeh(ch));

    // Pre-snapshot ground attachment link ([mine+0x178]) and deferred-delete queue ([objLib+0x60])
    // BEFORE orig(ch, obj) runs: successful PickUpObject zeros [mine+0x178] via 0x585D70 -> 0x5E0360 -> 0x575E70
    // and queues the mine for deferred removal via 0x5AAEE0, while leaving it in +0x6C/+0x70 until 0x5AB6A0.
    const void* const preObjLib = isMine ? SafeGetObjectLibrarySeh() : nullptr;
    const void* preWorldLink = nullptr;
    const bool hadWorldLinkBefore =
        isMine && SafeReadPtrSeh(obj, kAchObjWorldLinkOffset, preWorldLink) && preWorldLink != nullptr;
    bool wasQueuedForDeleteBefore = false;
    if (isMine && preObjLib != nullptr) {
        SafeIsObjectQueuedForDeleteInObjLibSeh(preObjLib, obj, wasQueuedForDeleteBefore);
    }

    {
        ScopedPickUpFlag pickUpGuard;
        CharPickUpObjectFn orig = g_origCharPickUpObject.load(std::memory_order_acquire);
        if (orig) {
            orig(ch, obj);
        }
    }

    // Count only when a player sapper (DEMOLITION skill == 1) actually lifted an enemy/world mine
    // off the ground (confirmed via [mine+0x178] detach, deferred-delete queue [objLib+0x60], or library removal).
    // If pickup failed (e.g. full inventory), retail PickUpObject already overwrote [mine+0x7C/+0x80]
    // with the player sapper at RU 0x6F6130 / EN 0x6F6170 before checking capacity; record the mine ID
    // as non-player so subsequent retries still count for #5 and detonation never counts for #4.
    if (scope.active && isMine && !isOwnMine && isPlayerChar && isSapper && IsSafeSinglePlayerSession()) {
        const bool isCharDestroyedAfter = SafeCallIsDestroyedSeh(ch);
        const MinePickupOutcome outcome = EvaluateMinePickupOutcome(
            SafeGetObjectLibrarySeh(),
            obj,
            objId,
            hadWorldLinkBefore,
            wasQueuedForDeleteBefore,
            wasCharAlive,
            isCharDestroyedAfter
        );
        if (outcome == MinePickupOutcome::PickedUp) {
            g_tracker->OnPlayerCharDisarmedMine(objId, true);
        } else if (outcome == MinePickupOutcome::FailedStillOnGround) {
            g_tracker->OnNonPlayerMineTouchedByFailedPickup(objId);
        }
    }
}

void __fastcall HookedRpgCharUseItem(void* rpgChar, void* /*edx*/, uint32_t itemType) {
    CallbackScope scope;
    uint32_t prevFlyMs = 0u;
    if (rpgChar && itemType == 5u) {
        int32_t rawPrevFlyMs = 0;
        if (SafeReadI32Seh(rpgChar, kCharRpgFlyTimerOffset, rawPrevFlyMs)) {
            prevFlyMs = NormalizeSignedFlyTimerMs(rawPrevFlyMs);
        }
    }
    RpgCharUseItemFn orig = g_origRpgCharUseItem.load(std::memory_order_acquire);
    if (orig) {
        orig(rpgChar, itemType);
    }
    if (itemType == 5u && scope.active && IsSafeSinglePlayerSession()) {
        const void* const localPlayer = SafeGetLocalPlayerSeh();
        const uint32_t charId = SafeFindPlayerCharIdForRpgCharSeh(rpgChar, localPlayer);
        if (charId != 0u) {
            g_tracker->OnPlayerCharUsedFly(charId, prevFlyMs);
            if (prevFlyMs == 0u) {
                BW_LOG_INFO("Achievements: Fly stimulant activated (charId=%u).", charId);
            }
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
    t_grenadeWaveCoord.Reset();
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
        t_grenadeWaveCoord.Reset();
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

// ---------------------------------------------------------------------------
// Exported Pure Helpers (Unit-Tested Directly)
// ---------------------------------------------------------------------------

uint32_t NormalizeSignedFlyTimerMs(int32_t rawTimerMs) noexcept {
    return (rawTimerMs > 0) ? static_cast<uint32_t>(rawTimerMs) : 0u;
}

const void* SafeResolveScriptCharOwner(const void* scriptElem) noexcept {
    return SafeResolveScriptCharOwnerSeh(scriptElem);
}

bool SafeIsObjectQueuedForDeleteInObjLib(
    const void* objLib,
    const void* targetObj,
    bool& outQueued
) noexcept {
    return SafeIsObjectQueuedForDeleteInObjLibSeh(objLib, targetObj, outQueued);
}

MinePickupOutcome EvaluateMinePickupOutcome(
    const void* objLib,
    const void* mineObj,
    uint32_t mineObjId,
    bool hadWorldLinkBefore,
    bool wasQueuedForDeleteBefore,
    bool wasCharAliveBefore,
    bool isCharDestroyedAfter
) noexcept {
    if (!wasCharAliveBefore || isCharDestroyedAfter) {
        return MinePickupOutcome::AbortedOrExploded;
    }

    uint8_t explodedFlag = 0u;
    if (mineObj != nullptr && SafeReadU8Seh(mineObj, kAchMineExplodedFlagOffset, explodedFlag) && explodedFlag != 0u) {
        return MinePickupOutcome::AbortedOrExploded;
    }

    const void* postWorldLink = nullptr;
    const bool detachedFromWorld =
        hadWorldLinkBefore &&
        mineObj != nullptr &&
        SafeReadPtrSeh(mineObj, kAchObjWorldLinkOffset, postWorldLink) &&
        postWorldLink == nullptr;

    bool queuedForDeleteAfter = false;
    const bool deleteQueueOk = SafeIsObjectQueuedForDeleteInObjLibSeh(objLib, mineObj, queuedForDeleteAfter);
    const bool newlyQueuedForDelete = deleteQueueOk && !wasQueuedForDeleteBefore && queuedForDeleteAfter;

    bool mineStillActive = true;
    const bool objLibOk = SafeQueryObjectActiveInObjLibSeh(objLib, mineObjId, mineStillActive);
    const bool removedFromLibrary = objLibOk && !mineStillActive;

    if (detachedFromWorld || newlyQueuedForDelete || removedFromLibrary) {
        return MinePickupOutcome::PickedUp;
    }
    return MinePickupOutcome::FailedStillOnGround;
}

HostileCrewVehicleSnapshot FindIntactHostileVehicleHoldingCharInObjLib(
    const void* objLib,
    const void* ch,
    const void* localPlayer,
    DiplomacyLowerBoundFn lowerBoundFn
) noexcept {
    return SafeFindIntactHostileVehicleHoldingCharInObjLibSeh(objLib, ch, localPlayer, lowerBoundFn);
}

uint32_t FindPlayerCharIdForRpgCharInObjLib(
    const void* objLib,
    const void* rpgChar,
    const void* localPlayer
) noexcept {
    return SafeFindPlayerCharIdForRpgCharInObjLibSeh(objLib, rpgChar, localPlayer);
}

bool CheckTigerVisibleToPlayerInObjLib(
    const void* objLib,
    const void* localPlayer
) noexcept {
    return SafeCheckTigerVisibleToPlayerInObjLibSeh(objLib, localPlayer);
}

bool IsPlayerHostileToLocalPlayerWithLookup(
    const void* targetPlayer,
    const void* localPlayer,
    DiplomacyLowerBoundFn lowerBoundFn
) noexcept {
    if (!targetPlayer || !localPlayer || targetPlayer == localPlayer || !lowerBoundFn) {
        return false;
    }
    uint32_t targetPlayerId = 0u;
    if (!SafeReadU32Seh(targetPlayer, kAchPlayerIdOffset, targetPlayerId)) {
        return false;
    }
    const auto* const localBytes = static_cast<const uint8_t*>(localPlayer);
    const void* const mapThis = localBytes + kAchPlayerDiplomacyMapOffset;
    const void* mapHead = nullptr;
    if (!SafeReadPtrSeh(mapThis, kAchDiplomacyMapHeadOffset, mapHead) || !mapHead) {
        return false;
    }
    const void* const node = SafeCallDiplomacyLowerBoundSeh(lowerBoundFn, mapThis, &targetPlayerId);
    if (!node || node == mapHead) {
        return false;
    }
    uint32_t nodeKey = 0u;
    uint32_t relation = 0u;
    if (!SafeReadU32Seh(node, kAchDiplomacyNodeKeyOffset, nodeKey) || nodeKey != targetPlayerId) {
        return false;
    }
    if (!SafeReadU32Seh(node, kAchDiplomacyNodeRelationOffset, relation)) {
        return false;
    }
    return relation == kAchDiplomacyRelationEnemy;
}

bool IsPartyObjectHostileToPlayerWithLookup(
    const void* obj,
    const void* localPlayer,
    DiplomacyLowerBoundFn lowerBoundFn
) noexcept {
    if (!obj || !localPlayer || !lowerBoundFn) {
        return false;
    }
    const void* objPlayer = nullptr;
    if (!SafeReadPtrSeh(obj, kObjPartyPlayerOffset, objPlayer) || !objPlayer) {
        return false;
    }
    return IsPlayerHostileToLocalPlayerWithLookup(objPlayer, localPlayer, lowerBoundFn);
}

bool IsExplosivePlantedByPlayer(const void* obj, const void* localPlayer) noexcept {
    if (!obj || !localPlayer) {
        return false;
    }
    const void* planterPlayer = nullptr;
    if (SafeReadPtrSeh(obj, kAchMinePlanterPlayerOffset, planterPlayer) && planterPlayer == localPlayer) {
        return true;
    }
    const void* planterObj = nullptr;
    if (SafeReadPtrSeh(obj, kAchMinePlanterObjOffset, planterObj) &&
        planterObj != nullptr &&
        IsPartyObjectOwnedByPlayer(planterObj, localPlayer)) {
        return true;
    }
    return false;
}

bool IsMineOwnedByPlayerForDisarm(
    const void* mineObj,
    uint32_t mineObjId,
    const void* localPlayer,
    const AchievementTrackerCore* tracker
) noexcept {
    if (tracker && mineObjId != 0u) {
        if (tracker->IsNonPlayerMine(mineObjId)) {
            return false;
        }
        if (tracker->IsPlayerPlacedMine(mineObjId)) {
            return true;
        }
    }
    return IsExplosivePlantedByPlayer(mineObj, localPlayer);
}

const void* ExtractDamageInfoSourcePtr(const RetailDamageInfoPod& dmg) noexcept {
    // Retail CY2KKIBasicObject::ApplyDamage (0x57CE70) reads DamageSource* at [esp+0x2C] = DamageInfo.words[5] (+0x14).
    const uintptr_t raw = static_cast<uintptr_t>(dmg.words[5]);
    if (raw < 0x10000u || raw >= 0xFFFF0000u) {
        return nullptr;
    }
    return reinterpret_cast<const void*>(raw);
}

void ResolveEffectiveDamageAttacker(
    const ThreadDamageContext& ctx,
    const RetailDamageInfoPod& dmg,
    const void*& outAttackerObj,
    const void*& outAttackerPlayer
) noexcept {
    if (ctx.suppressDamageSourceFallback) {
        outAttackerObj = nullptr;
        outAttackerPlayer = nullptr;
        return;
    }
    outAttackerObj = ctx.ownerPtr;
    outAttackerPlayer = ctx.ownerPlayerPtr;
    if (!outAttackerObj && !outAttackerPlayer) {
        if (const void* dmgSrc = ExtractDamageInfoSourcePtr(dmg)) {
            SafeReadPtrSeh(dmgSrc, kAchDamageSourceOwnerObjOffset, outAttackerObj);
            SafeReadPtrSeh(dmgSrc, kAchDamageSourcePlayerOffset, outAttackerPlayer);
        }
    }
}

uint32_t GrenadeWaveCoordinator::BeginDirectHit(
    uintptr_t callerRetAddr,
    const AreaSplashCallerSites& sites,
    const void* victim,
    uint32_t victimClass,
    uint32_t ammoId,
    const void* damageSource,
    uint32_t freshWaveId
) noexcept {
    if (ammoId != kAchAmmoGrenade || victim == nullptr || damageSource == nullptr || freshWaveId == 0u) {
        return 0u;
    }
    const bool victimIsUnit = (victimClass == kAchObjClassUnit || victimClass == kAchObjClassAirUnit);
    // CY2KKIUnit*::ApplyWeaponDamage (RU 0x71D590 / EN 0x71D5D0 and open-hatch overrides 2S3/HUMMER/T55/T80)
    // calls 0x57CB70 on `unit` first and then sequentially forwards crew_i->vfunc_1AC (0x57CB70) with the same
    // ammoDataset and damageSource before 0x5C963E calls AreaSplashDmg(..., source, excludeObj = unit).
    // Reuse pendingWaveId and preserve pendingDirectVictimPtr = unit across those crew-forwarding calls,
    // while never treating a top-level direct hit at 0x5C9586 (rocketDirectHitRet) or a new vehicle hit as forwarding.
    if (pendingActive &&
        pendingDirectVictimIsUnit &&
        victimClass == kAchObjClassChar &&
        damageSource == pendingSourcePtr &&
        sites.rocketDirectHitRet != 0u &&
        callerRetAddr != sites.rocketDirectHitRet) {
        return pendingWaveId;
    }
    pendingSourcePtr = damageSource;
    pendingDirectVictimPtr = victim;
    pendingDirectVictimIsUnit = victimIsUnit;
    pendingWaveId = freshWaveId;
    pendingActive = true;
    return freshWaveId;
}

uint32_t GrenadeWaveCoordinator::ResolveAreaSplash(
    uintptr_t callerRetAddr,
    const AreaSplashCallerSites& sites,
    const void* source,
    const void* excludeObj,
    uint32_t resolvedAmmoId,
    uint32_t freshWaveId
) noexcept {
    if (pendingActive &&
        resolvedAmmoId == kAchAmmoGrenade &&
        sites.rocketRet2 != 0u &&
        callerRetAddr == sites.rocketRet2 &&
        source != nullptr &&
        excludeObj != nullptr &&
        source == pendingSourcePtr &&
        excludeObj == pendingDirectVictimPtr) {
        const uint32_t sharedWaveId = pendingWaveId;
        Reset();
        return sharedWaveId;
    }
    if (pendingActive &&
        ((sites.rocketRet1 != 0u && callerRetAddr == sites.rocketRet1) ||
         (sites.rocketRet2 != 0u && callerRetAddr == sites.rocketRet2))) {
        Reset();
    }
    return freshWaveId;
}

void GrenadeWaveCoordinator::Reset() noexcept {
    pendingSourcePtr = nullptr;
    pendingDirectVictimPtr = nullptr;
    pendingWaveId = 0u;
    pendingDirectVictimIsUnit = false;
    pendingActive = false;
}

ThreadDamageContext BuildWeaponDamageContext(
    const void* ammoDataset,
    const void* damageSource
) noexcept {
    ThreadDamageContext ctx{};
    ctx.sourcePtr = const_cast<void*>(damageSource);
    if (ammoDataset) {
        uint32_t ammoId = 0u;
        if (SafeReadU32Seh(ammoDataset, kAchAmmoDatasetIdOffset, ammoId)) {
            ctx.ammoId = ammoId;
        }
    }
    if (damageSource) {
        const void* ownerObj = nullptr;
        const void* ownerPlayer = nullptr;
        if (SafeReadPtrSeh(damageSource, kAchDamageSourceOwnerObjOffset, ownerObj)) {
            ctx.ownerPtr = const_cast<void*>(ownerObj);
        }
        if (SafeReadPtrSeh(damageSource, kAchDamageSourcePlayerOffset, ownerPlayer)) {
            ctx.ownerPlayerPtr = const_cast<void*>(ownerPlayer);
        }
    }
    return ctx;
}

ThreadDamageContext BuildExplosiveDetonationContext(
    void* explosiveObj,
    bool isTrackedNonPlayerMine
) noexcept {
    ThreadDamageContext next{};
    next.inMineOrC4 = true;
    if (explosiveObj) {
        next.sourcePtr = static_cast<uint8_t*>(explosiveObj) + kAchObjDamageSourceOffset;
        if (isTrackedNonPlayerMine) {
            // Original enemy/world mine polluted by a failed PickUpObject: suppress player attribution
            // and prevent ApplyDamage from falling back to polluted DamageInfo.words[5].
            next.suppressDamageSourceFallback = true;
            return next;
        }
        const void* planterObj = nullptr;
        const void* planterPlayer = nullptr;
        if (SafeReadPtrSeh(explosiveObj, kAchMinePlanterObjOffset, planterObj)) {
            next.ownerPtr = const_cast<void*>(planterObj);
        }
        if (SafeReadPtrSeh(explosiveObj, kAchMinePlanterPlayerOffset, planterPlayer)) {
            next.ownerPlayerPtr = const_cast<void*>(planterPlayer);
        }
    }
    return next;
}

ThreadDamageContext BuildAreaSplashDamageContext(
    uintptr_t callerRetAddr,
    const AreaSplashCallerSites& sites,
    void* source,
    void* excludeObj,
    uint32_t splashWaveId,
    bool isTrackedNonPlayerMine
) noexcept {
    ThreadDamageContext ctx{};
    ctx.splashWaveId = splashWaveId;
    ctx.sourcePtr = source;

    if (source) {
        const void* ownerObj = nullptr;
        const void* ownerPlayer = nullptr;
        if (SafeReadPtrSeh(source, kAchDamageSourceOwnerObjOffset, ownerObj)) {
            ctx.ownerPtr = const_cast<void*>(ownerObj);
        }
        if (SafeReadPtrSeh(source, kAchDamageSourcePlayerOffset, ownerPlayer)) {
            ctx.ownerPlayerPtr = const_cast<void*>(ownerPlayer);
        }
    }

    if (callerRetAddr == 0u || !source) {
        return ctx;
    }

    // 1. CY2KKIRocket splash callers (source == rocket + 0x6C, ammoDataset == [rocket + 0x16C], ammoId == [ammoDataset + 0x08]).
    if ((sites.rocketRet1 != 0u && callerRetAddr == sites.rocketRet1) ||
        (sites.rocketRet2 != 0u && callerRetAddr == sites.rocketRet2)) {
        const uintptr_t srcAddr = reinterpret_cast<uintptr_t>(source);
        if (srcAddr >= kAchObjDamageSourceOffset + 0x10000u) {
            const uint8_t* const rocket = static_cast<const uint8_t*>(source) - kAchObjDamageSourceOffset;
            const void* ammoDataset = nullptr;
            uint32_t ammoId = 0u;
            if (SafeReadPtrSeh(rocket, kAchRocketAmmoDatasetOffset, ammoDataset) &&
                ammoDataset != nullptr &&
                SafeReadU32Seh(ammoDataset, kAchAmmoDatasetIdOffset, ammoId)) {
                ctx.ammoId = ammoId;
            }
        }
        return ctx;
    }

    // 2. CY2KKIWeapon splash callers (source == weapon + 0x4C, ammoSlot == [weapon + 0xF4], ammoDataset == [ammoSlot + 0x30]).
    for (uintptr_t weaponRet : sites.weaponRets) {
        if (weaponRet != 0u && callerRetAddr == weaponRet) {
            const uintptr_t srcAddr = reinterpret_cast<uintptr_t>(source);
            if (srcAddr >= kAchWeaponDamageSourceOffset + 0x10000u) {
                const uint8_t* const weapon = static_cast<const uint8_t*>(source) - kAchWeaponDamageSourceOffset;
                const void* ammoSlot = nullptr;
                const void* ammoDataset = nullptr;
                uint32_t ammoId = 0u;
                if (SafeReadPtrSeh(weapon, kAchWeaponAmmoSlotOffset, ammoSlot) &&
                    ammoSlot != nullptr &&
                    SafeReadPtrSeh(ammoSlot, kAchAmmoSlotDatasetOffset, ammoDataset) &&
                    ammoDataset != nullptr &&
                    SafeReadU32Seh(ammoDataset, kAchAmmoDatasetIdOffset, ammoId)) {
                    ctx.ammoId = ammoId;
                }
            }
            return ctx;
        }
    }

    // 3. CY2KKIBasicObject OnDestroy splash caller (source == basicObj + 0x6C, excludeObj == basicObj).
    if (sites.basicObjDestroyRet != 0u && callerRetAddr == sites.basicObjDestroyRet) {
        const void* basicObj = excludeObj;
        if (!basicObj) {
            const uintptr_t srcAddr = reinterpret_cast<uintptr_t>(source);
            if (srcAddr >= kAchObjDamageSourceOffset + 0x10000u) {
                basicObj = static_cast<const uint8_t*>(source) - kAchObjDamageSourceOffset;
            }
        }
        uint32_t srcClass = 0u;
        if (basicObj &&
            SafeReadU32Seh(basicObj, kObjClassTypeOffset, srcClass) &&
            (srcClass == kAchObjClassMine || srcClass == kAchObjClassTimeBomb)) {
            ctx.inMineOrC4 = true;
            if (srcClass == kAchObjClassMine && isTrackedNonPlayerMine) {
                ctx.ownerPtr = nullptr;
                ctx.ownerPlayerPtr = nullptr;
                ctx.suppressDamageSourceFallback = true;
            }
        }
        return ctx;
    }

    return ctx;
}

ThreadDamageContext GetCurrentThreadDamageContext() noexcept {
    return t_dmgCtx;
}

bool ShouldRecordMissionExtro(
    const void* missionContext,
    long origHr,
    uint32_t extroNumber
) noexcept {
    return missionContext != nullptr && SUCCEEDED(static_cast<HRESULT>(origHr)) && extroNumber != 0u;
}

ScopedThreadDamageContext::ScopedThreadDamageContext(const ThreadDamageContext& next) noexcept
    : prev_(t_dmgCtx) {
    ThreadDamageContext clean = next;
    clean.depth = prev_.depth + 1;
    t_dmgCtx = clean;
}

ScopedThreadDamageContext::~ScopedThreadDamageContext() noexcept {
    t_dmgCtx = prev_;
}

bool InstallAchievementsPatch(const Config& cfg) {
    if (!cfg.enabled) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);

    // Phase 1: Scan all AoB signatures BEFORE installing any MinHook prologue detours
    // so adjacent hook sites (e.g. 0x57CE60 right before 0x57CE70) can never interfere.
    auto scanUnique = [exeBase](const sig::SignatureSpec& spec) -> std::optional<uintptr_t> {
        const auto addr = ScanModuleSectionUnique(exeBase, spec.section, spec.pattern);
        if (!addr) {
            BW_LOG_WARN("Achievements: signature not found for %s.", spec.name);
        }
        return addr;
    };

    const auto objSlotSite             = scanUnique(sig::kObjectLibrarySlot);
    const auto playerSlotSite          = scanUnique(sig::kPlayerLibrarySlot);
    const auto diplomacySite           = scanUnique(sig::kAchDiplomacyLookupCallSite);
    const auto unitFindSmokeAddr       = scanUnique(sig::kAchUnitFindSmokeWeapon);
    const auto missionConsoleAddr      = scanUnique(sig::kAchMissionConsoleDispatch);
    const auto bunkerConsoleAddr       = scanUnique(sig::kAchBunkerConsoleDispatch);
    const auto applyDamageAddr         = scanUnique(sig::kAchApplyDamage);
    const auto applyWeaponDamageAddr   = scanUnique(sig::kAchApplyWeaponDamage);
    const auto flameConeDmgAddr        = scanUnique(sig::kAchFlameConeDmg);
    const auto areaSplashDmgAddr       = scanUnique(sig::kAchAreaSplashDmg);
    const auto dialogStartAddr         = scanUnique(sig::kAchDialogStart);
    const auto setMissionExtroAddr     = scanUnique(sig::kAchSetMissionExtro);
    const auto missionStateExecAddr    = scanUnique(sig::kAchMissionStateExecute);
    const auto unitSetPlayerAddr       = scanUnique(sig::kAchUnitSetPlayer);
    const auto unitThrowSmokeAddr      = scanUnique(sig::kAchUnitThrowSmoke);
    const auto charClimbOnStartAddr    = scanUnique(sig::kAchCharClimbOnStart);
    const auto charFernglasOnStartAddr = scanUnique(sig::kAchCharFernglasOnStart);
    const auto charFernglasOnEndAddr   = scanUnique(sig::kAchCharFernglasOnEnd);
    const auto charPickUpObjectAddr    = scanUnique(sig::kAchCharPickUpObject);
    const auto rpgCharUseItemAddr      = scanUnique(sig::kAchRpgCharUseItem);
    const auto setDamageSourceAddr     = scanUnique(sig::kAchBasicObjSetDamageSource);
    const auto mineCheckTriggerAddr    = scanUnique(sig::kAchMineCheckTrigger);
    const auto mineExplodeAddr         = scanUnique(sig::kAchMineExplode);
    const auto timeBombExplodeAddr     = scanUnique(sig::kAchTimeBombExplode);

    const auto basicObjSplashSite = scanUnique(sig::kAchBasicObjDestroySplashSite);
    const auto rocketSplashSite1  = scanUnique(sig::kAchRocketSplashSite1);
    const auto rocketSplashSite2  = scanUnique(sig::kAchRocketSplashSite2);
    const auto rocketDirectHitSite = scanUnique(sig::kAchRocketDirectHitSite);
    const auto weaponSplashSite1  = scanUnique(sig::kAchWeaponSplashSite1);
    const auto weaponSplashSite2  = scanUnique(sig::kAchWeaponSplashSite2);
    const auto weaponSplashSite3  = scanUnique(sig::kAchWeaponSplashSite3);
    const auto weaponSplashSite4  = scanUnique(sig::kAchWeaponSplashSite4);
    const auto weaponSplashSite5  = scanUnique(sig::kAchWeaponSplashSite5);

    // Resolve global slots and helper pointers before enabling any detours.
    if (objSlotSite) {
        uint32_t slotVa = 0u;
        std::memcpy(&slotVa, reinterpret_cast<const uint8_t*>(*objSlotSite) + sig::kObjectLibrarySlotImmOffset, sizeof(slotVa));
        g_objectLibrarySlotAddr.store(slotVa, std::memory_order_release);
    }
    if (playerSlotSite) {
        uint32_t slotVa = 0u;
        std::memcpy(&slotVa, reinterpret_cast<const uint8_t*>(*playerSlotSite) + sig::kPlayerLibrarySlotDispOffset, sizeof(slotVa));
        g_playerLibrarySlotAddr.store(slotVa, std::memory_order_release);
    }
    if (diplomacySite) {
        const auto lowerBoundVa = sig::DecodeAchDiplomacyLowerBoundVa(
            reinterpret_cast<const uint8_t*>(*diplomacySite),
            sig::kAchDiplomacyLookupNextOffset,
            static_cast<uint32_t>(*diplomacySite)
        );
        if (lowerBoundVa) {
            g_diplomacyLowerBoundFn.store(
                reinterpret_cast<DiplomacyLowerBoundFn>(static_cast<uintptr_t>(*lowerBoundVa)),
                std::memory_order_release
            );
        } else {
            BW_LOG_WARN("Achievements: failed to decode diplomacy lower_bound from ACH_DIPLOMACY_LOOKUP_CALL_SITE.");
        }
    }
    if (unitFindSmokeAddr) {
        g_unitFindSmokeWeaponFn.store(
            reinterpret_cast<UnitFindSmokeWeaponFn>(*unitFindSmokeAddr),
            std::memory_order_release
        );
    }
    if (setMissionExtroAddr) {
        const auto ctxSlotVa = sig::DecodeAchMissionExtroContextSlotVa(
            reinterpret_cast<const uint8_t*>(*setMissionExtroAddr),
            16u
        );
        if (ctxSlotVa) {
            g_missionExtroContextSlotAddr.store(static_cast<uintptr_t>(*ctxSlotVa), std::memory_order_release);
        } else {
            BW_LOG_WARN("Achievements: failed to decode mission context slot from ACH_SET_MISSION_EXTRO.");
        }
    }

    g_areaSplashSites = AreaSplashCallerSites{};
    if (basicObjSplashSite)  g_areaSplashSites.basicObjDestroyRet = *basicObjSplashSite + sig::kAchBasicObjDestroySplashRetOffset;
    if (rocketSplashSite1)   g_areaSplashSites.rocketRet1         = *rocketSplashSite1 + sig::kAchRocketSplashSite1RetOffset;
    if (rocketSplashSite2)   g_areaSplashSites.rocketRet2         = *rocketSplashSite2 + sig::kAchRocketSplashSite2RetOffset;
    if (rocketDirectHitSite) g_areaSplashSites.rocketDirectHitRet = *rocketDirectHitSite + sig::kAchRocketDirectHitRetOffset;
    if (weaponSplashSite1)   g_areaSplashSites.weaponRets[0]      = *weaponSplashSite1 + sig::kAchWeaponSplashSite1RetOffset;
    if (weaponSplashSite2)  g_areaSplashSites.weaponRets[1]      = *weaponSplashSite2 + sig::kAchWeaponSplashSite2RetOffset;
    if (weaponSplashSite3)  g_areaSplashSites.weaponRets[2]      = *weaponSplashSite3 + sig::kAchWeaponSplashSite3RetOffset;
    if (weaponSplashSite4)  g_areaSplashSites.weaponRets[3]      = *weaponSplashSite4 + sig::kAchWeaponSplashSite4RetOffset;
    if (weaponSplashSite5)  g_areaSplashSites.weaponRets[4]      = *weaponSplashSite5 + sig::kAchWeaponSplashSite5RetOffset;

    g_backend = std::make_unique<LocalJsonAchievementBackend>(ResolveDefaultAchievementsPathW());
    g_backend->Load();
    g_tracker = std::make_unique<AchievementTrackerCore>(g_backend.get(), &PushAchievementToastToDdraw);

    auto installAt = [](const char* name, std::optional<uintptr_t> addr, void* detour, void*& targetSlot, auto& origAtomic) -> bool {
        if (!addr) {
            return false;
        }
        void* const target = reinterpret_cast<void*>(*addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_WARN("Achievements: MH_CreateHook(%s) failed: %d", name, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);
        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_WARN("Achievements: MH_EnableHook(%s) failed: %d", name, static_cast<int>(enableSt));
            MH_RemoveHook(target);
            targetSlot = nullptr;
            origAtomic.store(nullptr, std::memory_order_release);
            return false;
        }
        return true;
    };

    // Phase 2: Console cheat hooks are mandatory; fail closed if either fails to install.
    const bool missionConsoleOk = installAt(
        sig::kAchMissionConsoleDispatch.name, missionConsoleAddr,
        reinterpret_cast<void*>(&HookedMissionConsoleDispatch), g_missionConsoleTarget, g_origMissionConsole
    );
    const bool bunkerConsoleOk = installAt(
        sig::kAchBunkerConsoleDispatch.name, bunkerConsoleAddr,
        reinterpret_cast<void*>(&HookedBunkerConsoleDispatch), g_bunkerConsoleTarget, g_origBunkerConsole
    );
    if (!missionConsoleOk || !bunkerConsoleOk) {
        BW_LOG_ERROR(
            "Achievements: mandatory console cheat hooks failed (mission=%d, bunker=%d); disabling achievements fail-closed.",
            missionConsoleOk ? 1 : 0,
            bunkerConsoleOk ? 1 : 0
        );
        g_tracker->SetAntiCheatHooksInstalled(false);
        UninstallAchievementsPatch();
        return false;
    }

    int hookedCount = 2;
    hookedCount += installAt(sig::kAchApplyDamage.name, applyDamageAddr, reinterpret_cast<void*>(&HookedApplyDamage), g_applyDamageTarget, g_origApplyDamage) ? 1 : 0;
    hookedCount += installAt(sig::kAchApplyWeaponDamage.name, applyWeaponDamageAddr, reinterpret_cast<void*>(&HookedApplyWeaponDamage), g_applyWeaponDamageTarget, g_origApplyWeaponDamage) ? 1 : 0;
    hookedCount += installAt(sig::kAchFlameConeDmg.name, flameConeDmgAddr, reinterpret_cast<void*>(&HookedFlameConeDmg), g_flameConeDmgTarget, g_origFlameConeDmg) ? 1 : 0;
    hookedCount += installAt(sig::kAchAreaSplashDmg.name, areaSplashDmgAddr, reinterpret_cast<void*>(&HookedAreaSplashDmg), g_areaSplashDmgTarget, g_origAreaSplashDmg) ? 1 : 0;
    hookedCount += installAt(sig::kAchDialogStart.name, dialogStartAddr, reinterpret_cast<void*>(&HookedDialogStart), g_dialogStartTarget, g_origDialogStart) ? 1 : 0;
    hookedCount += installAt(sig::kAchSetMissionExtro.name, setMissionExtroAddr, reinterpret_cast<void*>(&HookedSetMissionExtro), g_setMissionExtroTarget, g_origSetMissionExtro) ? 1 : 0;
    hookedCount += installAt(sig::kAchMissionStateExecute.name, missionStateExecAddr, reinterpret_cast<void*>(&HookedMissionStateExec), g_missionStateExecTarget, g_origMissionStateExec) ? 1 : 0;
    hookedCount += installAt(sig::kAchUnitSetPlayer.name, unitSetPlayerAddr, reinterpret_cast<void*>(&HookedUnitSetPlayer), g_unitSetPlayerTarget, g_origUnitSetPlayer) ? 1 : 0;
    hookedCount += installAt(sig::kAchUnitThrowSmoke.name, unitThrowSmokeAddr, reinterpret_cast<void*>(&HookedUnitThrowSmoke), g_unitThrowSmokeTarget, g_origUnitThrowSmoke) ? 1 : 0;
    hookedCount += installAt(sig::kAchCharClimbOnStart.name, charClimbOnStartAddr, reinterpret_cast<void*>(&HookedCharClimbOnStart), g_charClimbOnStartTarget, g_origCharClimbOnStart) ? 1 : 0;
    hookedCount += installAt(sig::kAchCharFernglasOnStart.name, charFernglasOnStartAddr, reinterpret_cast<void*>(&HookedCharFernglasOnStart), g_charFernglasOnStartTarget, g_origCharFernglasOnStart) ? 1 : 0;
    hookedCount += installAt(sig::kAchCharFernglasOnEnd.name, charFernglasOnEndAddr, reinterpret_cast<void*>(&HookedCharFernglasOnEnd), g_charFernglasOnEndTarget, g_origCharFernglasOnEnd) ? 1 : 0;
    hookedCount += installAt(sig::kAchCharPickUpObject.name, charPickUpObjectAddr, reinterpret_cast<void*>(&HookedCharPickUpObject), g_charPickUpObjectTarget, g_origCharPickUpObject) ? 1 : 0;
    hookedCount += installAt(sig::kAchRpgCharUseItem.name, rpgCharUseItemAddr, reinterpret_cast<void*>(&HookedRpgCharUseItem), g_rpgCharUseItemTarget, g_origRpgCharUseItem) ? 1 : 0;
    hookedCount += installAt(sig::kAchBasicObjSetDamageSource.name, setDamageSourceAddr, reinterpret_cast<void*>(&HookedBasicObjSetDamageSource), g_basicObjSetDamageSourceTarget, g_origBasicObjSetDamageSource) ? 1 : 0;
    hookedCount += installAt(sig::kAchMineCheckTrigger.name, mineCheckTriggerAddr, reinterpret_cast<void*>(&HookedMineCheckTrigger), g_mineCheckTriggerTarget, g_origMineCheckTrigger) ? 1 : 0;
    hookedCount += installAt(sig::kAchMineExplode.name, mineExplodeAddr, reinterpret_cast<void*>(&HookedMineExplode), g_mineExplodeTarget, g_origMineExplode) ? 1 : 0;
    hookedCount += installAt(sig::kAchTimeBombExplode.name, timeBombExplodeAddr, reinterpret_cast<void*>(&HookedTimeBombExplode), g_timeBombExplodeTarget, g_origTimeBombExplode) ? 1 : 0;

    RegisterMissionSaveLoadObserver(&OnMissionSavedAchievements, &OnMissionLoadedAchievements);
    RegisterMissionLifecycleCallback(&OnMissionLifecycleChangedAchievements);
    RegisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndAchievements);

    BW_LOG_INFO(
        "Achievements: active (%d/20 hooks installed, unlocked=%u/%u, store='%s').",
        hookedCount,
        g_backend->GetUnlockedCount(),
        kAchievementCount,
        WidePathToUtf8(g_backend->StoragePath()).c_str()
    );
    return true;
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
    disableOne(g_mineExplodeTarget);
    disableOne(g_mineCheckTriggerTarget);
    disableOne(g_basicObjSetDamageSourceTarget);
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
        removeOne(g_mineExplodeTarget, g_origMineExplode);
        removeOne(g_mineCheckTriggerTarget, g_origMineCheckTrigger);
        removeOne(g_basicObjSetDamageSourceTarget, g_origBasicObjSetDamageSource);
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

        g_diplomacyLowerBoundFn.store(nullptr, std::memory_order_release);
        g_unitFindSmokeWeaponFn.store(nullptr, std::memory_order_release);
        g_missionExtroContextSlotAddr.store(0u, std::memory_order_release);
        g_areaSplashSites = AreaSplashCallerSites{};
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
