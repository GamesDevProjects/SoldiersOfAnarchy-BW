#pragma once

#include "common/bw_config.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace bw {

// Retail CY2KItem / CY2KKIChar / CAnimationObject / C3DNode struct offsets (RU == EN v1.1.2.178).
inline constexpr uint32_t kCharClassTypeCharacter = 4u;

inline constexpr uint32_t kCharTypeIdConMann      = 0xBB8u; // 3000 -> rigId 0
inline constexpr uint32_t kCharTypeIdConFrau      = 0xBB9u; // 3001 -> rigId 1
inline constexpr uint32_t kCharTypeIdUnbornKnight = 0xBBAu; // 3002 -> rigId 4
inline constexpr uint32_t kCharTypeIdNitroMan     = 0xBBBu; // 3003 -> rigId 2
inline constexpr uint32_t kCharTypeIdBoy          = 0xBBCu; // 3004 -> vanilla fallback
inline constexpr uint32_t kCharTypeIdGirl         = 0xBBDu; // 3005 -> vanilla fallback
inline constexpr uint32_t kCharTypeIdMonk         = 0xBBEu; // 3006 -> rigId 3
inline constexpr uint32_t kCharTypeIdMutant       = 0xBBFu; // 3007 -> vanilla fallback

inline constexpr uint32_t kY2kItemFlagApplyTint = 0x20u;

inline constexpr uint32_t kCharGruntMalePoolSize = 24u;
inline constexpr uint32_t kCharGruntFemalePoolSize = 8u;
inline constexpr float kCharMaxFrameDeltaSec = 0.25f;

// Maps retail CY2KKIChar typeId ([owner + 0x04]) to Stage 8 combat rigId (0..4).
// Returns std::nullopt for non-combat rigs (boy, girl, mutant) and non-character IDs.
constexpr std::optional<uint32_t> MapCharTypeIdToRigId(uint32_t typeId) noexcept {
    switch (typeId) {
        case kCharTypeIdConMann:      return 0u; // con_mann
        case kCharTypeIdConFrau:      return 1u; // con_frau
        case kCharTypeIdNitroMan:     return 2u; // nitro_man
        case kCharTypeIdMonk:         return 3u; // monk
        case kCharTypeIdUnbornKnight: return 4u; // unbornknight
        default:                      return std::nullopt;
    }
}

// Converts retail continuous millisecond animation timestamp and clip FPS into floatFrame.
// Falls back to 10 FPS when fps == 0.
constexpr float ComputeCharFloatFrame(uint32_t animTimeMs, uint32_t fps) noexcept {
    const uint32_t effectiveFps = (fps > 0u) ? fps : 10u;
    return static_cast<float>(animTimeMs) * (static_cast<float>(effectiveFps) / 1000.0f);
}

// Resolves CY2KItem tint color while preserving intentional pitch-black (0x000000) tints:
// sets alpha to 0xFF when flag 0x20 is active so Dx7SkinnedCharPass::UnpackTintRgb does not
// confuse 0x000000 with an uninitialized zero struct; returns 0xFFFFFFFF otherwise.
constexpr uint32_t ResolveCharTintRgb(uint32_t itemFlags, uint32_t rawTintRgb) noexcept {
    if ((itemFlags & kY2kItemFlagApplyTint) != 0u) {
        return rawTintRgb | 0xFF000000u;
    }
    return 0xFFFFFFFFu;
}

// Deterministic 32-bit avalanche mix (MurmurHash3 fmix32) for objectId grunt face routing.
constexpr uint32_t MixCharObjectId32(uint32_t x) noexcept {
    x ^= x >> 16u;
    x *= 0x85EBCA6Bu;
    x ^= x >> 13u;
    x *= 0xC2B2AE35u;
    x ^= x >> 16u;
    return x;
}

// Resolves head texture key hash from g_charTexTable relPath and persistent objectId:
// - Strictly for the 8 bare generic male heads (head_man_1a..1d, head_man_2a..2d), routes
//   deterministically via objectId avalanche mix mod 24 to CharKeyHash("grunt_m_00".."grunt_m_23").
// - Strictly for the 5 bare generic female heads (head_woman_1a,1b,1c,1e,1f), routes
//   deterministically via objectId avalanche mix mod 8 to CharKeyHash("grunt_f_00".."grunt_f_07").
// - Never randomizes head_man_3a or head12 (COTUC black balaclava masks) and never overrides
//   head01..57 portrait heads or armor heads: returns CharKeyHash(headRelPath) strictly 1:1.
uint32_t ResolveCharacterHeadHash(std::string_view headRelPath, uint32_t objectId) noexcept;

// Raw appearance inputs extracted from CY2KKIChar for rig-accurate attachment flag computation.
struct CharAppearanceInputs {
    uint32_t rigId = 0u;
    bool showBerret = false;
    bool showLonghair = false;
    bool showBeard = false;
    bool hasNvg = false;
    int32_t hitPoints = 1;
    uint8_t deadFlag = 0u;
};

// Computes BW_CHAR_ATTACH_* bitmask respecting per-rig retail submesh semantics.
uint32_t BuildCharAttachFlags(const CharAppearanceInputs& in) noexcept;

// Returns true iff nodeName begins (ASCII case-insensitive) with "dmyw_001" (socketId == 0)
// or "dmyw_002" (socketId == 1), matching both base names and suffixed variants (e.g. dmyw_001_sort2).
bool IsExpectedWeaponSocketNodeName(std::string_view nodeName, uint32_t socketId) noexcept;

// Monotonic per-frame delta timer that samples once per render frame and clamps to [0, 0.25]s.
class SkinnedCharFrameClock final {
public:
    void MarkNewFrame() noexcept;
    void Reset() noexcept;
    float GetFrameDeltaSec(int64_t nowTicks, int64_t ticksPerSec) noexcept;

private:
    bool hasPrevTicks_ = false;
    bool newFramePending_ = true;
    int64_t prevTicks_ = 0;
    float currentDeltaSec_ = 0.0f;
};

// Thread-local vanilla character submesh suppression / dual-pass tagging state shared with HookedMeshRender.
bool IsCharVanillaMeshSuppressed() noexcept;
bool IsCharVanillaMeshTagging() noexcept;
bool IsCurrentCharWeaponSocketNode(const void* node) noexcept;

// RAII guard suppressing (or tagging for dual-pass capture) vanilla character C3DMesh draws
// while exempting dmyw_001/dmyw_002 subtrees.
class ScopedCharVanillaMeshSuppress final {
public:
    ScopedCharVanillaMeshSuppress(
        const void* weaponSocket1,
        const void* weaponSocket2,
        bool tagInsteadOfSuppress = false
    ) noexcept;
    ~ScopedCharVanillaMeshSuppress() noexcept;

    ScopedCharVanillaMeshSuppress(const ScopedCharVanillaMeshSuppress&) = delete;
    ScopedCharVanillaMeshSuppress& operator=(const ScopedCharVanillaMeshSuppress&) = delete;

private:
    bool prevSuppress_ = false;
    bool prevTagOnly_ = false;
    const void* prevSocket1_ = nullptr;
    const void* prevSocket2_ = nullptr;
};

// RAII guard temporarily lifting vanilla mesh suppression and tagging inside a weapon socket subtree.
class ScopedCharVanillaMeshUnsuppress final {
public:
    ScopedCharVanillaMeshUnsuppress() noexcept;
    ~ScopedCharVanillaMeshUnsuppress() noexcept;

    ScopedCharVanillaMeshUnsuppress(const ScopedCharVanillaMeshUnsuppress&) = delete;
    ScopedCharVanillaMeshUnsuppress& operator=(const ScopedCharVanillaMeshUnsuppress&) = delete;

private:
    bool prevSuppress_ = false;
    bool prevTagOnly_ = false;
};

// Clears the live C3DNode* weapon socket override map (safe on mission/bunker transitions & shutdown).
void ClearSkinnedCharSocketCache() noexcept;

// Pure install-gating predicate for Stage 8 character hooks (requires both Enabled=1 and HdContent=1).
constexpr bool ShouldInstallSkinnedCharPatch(const Config& cfg) noexcept {
    return cfg.enabled && cfg.graphics.hdContent;
}

// Installs Stage 8 CY2KItem::Render, C3DNode::Render, and C3DNodeAnim::Evaluate hooks.
bool InstallSkinnedCharPatch(const Config& cfg);
void UninstallSkinnedCharPatch();

} // namespace bw
