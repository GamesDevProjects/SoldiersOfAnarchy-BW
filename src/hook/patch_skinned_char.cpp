#include "hook/patch_skinned_char.h"

#include "common/bw_aob.h"
#include "common/bw_char_pose.h"
#include "common/bw_dx7_bridge_abi.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_runtime.h"
#include "hook/patch_lod.h"
#include "hook/patch_pbr_bridge.h"
#include "hook/patch_render_pass.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

namespace bw {

namespace {

// Verified CY2KItem / CY2KKIChar / CAnimationObject / C3DNode struct offsets (RU == EN v1.1.2.178).
constexpr size_t kY2kItemFlagsOffset       = 0x30u;
constexpr size_t kY2kItemTintRgbOffset     = 0x34u;
constexpr size_t kY2kItemCameraDistOffset  = 0x58u;
constexpr size_t kY2kItemOwnerOffset       = 0x5Cu;
constexpr size_t kY2kItemLodBeginOffset    = 0x6Cu;
constexpr size_t kY2kItemLodEndOffset      = 0x70u;
constexpr size_t kY2kItemForcedMeshOffset  = 0x80u;
constexpr size_t kY2kItemFadeAlphaOffset   = 0x8Cu;

constexpr size_t kCharTypeIdOffset         = 0x04u;
constexpr size_t kCharClassTypeOffset      = 0x08u;
constexpr size_t kCharObjectIdOffset       = 0x10u;
constexpr size_t kCharHitPointsOffset      = 0x17Cu;
constexpr size_t kCharAnimObjectOffset     = 0x2D0u;
constexpr size_t kCharRootNodeOffset       = 0x2D4u;
constexpr size_t kCharRpgCharOffset        = 0x320u;
constexpr size_t kCharRpgNvgOffset         = 0x3Cu;
constexpr size_t kCharDeadFlagOffset       = 0x324u;
constexpr size_t kCharSocketDmyw001Offset  = 0x32Cu;
constexpr size_t kCharSocketDmyw002Offset  = 0x330u;
constexpr size_t kCharLonghairTexIdOffset  = 0x358u;
constexpr size_t kCharBodyTexIdOffset      = 0x35Cu;
constexpr size_t kCharBerretTexIdOffset    = 0x360u;
constexpr size_t kCharHeadTexIdOffset      = 0x364u;
constexpr size_t kCharBeardTexIdOffset     = 0x368u;
constexpr size_t kCharShowBeardOffset      = 0x374u;
constexpr size_t kCharShowLonghairOffset   = 0x375u;
constexpr size_t kCharShowBerretOffset     = 0x376u;
constexpr size_t kCharActiveAnimIdOffset   = 0x3DCu;

constexpr size_t kAnimObjActiveAnimIdOffset  = 0x34u;
constexpr size_t kAnimObjAnimDataOffset      = 0x3Cu;
constexpr size_t kAnimDataEntriesBeginOffset = 0x1Cu;
constexpr size_t kAnimDataEntriesEndOffset   = 0x20u;
constexpr size_t kAnimDataEntryStride        = 0x4Cu;
constexpr size_t kAnimDataEntryStemPtrOffset = 0x18u;
constexpr size_t kAnimDataEntryStemLenOffset = 0x1Cu;
constexpr size_t kAnimDataEntryFpsOffset     = 0x38u;
constexpr size_t kMaxAnimDataEntries         = 2048u;

constexpr size_t kC3dNodeLastEvalTimeOffset   = 0x28u;
constexpr size_t kC3dNodeTargetAnimTimeOffset = 0x2Cu;
constexpr size_t kC3dNodeAnimMemberOffset     = 0x48u;
constexpr size_t kC3dNodeLocalMatrixOffset    = 0x70u;
constexpr size_t kC3dNodeNamePtrOffset        = 0xBCu;
constexpr size_t kC3dNodeNameLenOffset        = 0xC0u;
constexpr uint32_t kC3dNodeInvalidateEvalTime = 0xFFFFFFFFu;

constexpr size_t kCharTexRelPathMaxBytes = 260u;

constexpr std::array<uint32_t, kCharGruntMalePoolSize> kGruntMalePoolHashes{{
    CharKeyHash("grunt_m_00"), CharKeyHash("grunt_m_01"), CharKeyHash("grunt_m_02"), CharKeyHash("grunt_m_03"),
    CharKeyHash("grunt_m_04"), CharKeyHash("grunt_m_05"), CharKeyHash("grunt_m_06"), CharKeyHash("grunt_m_07"),
    CharKeyHash("grunt_m_08"), CharKeyHash("grunt_m_09"), CharKeyHash("grunt_m_10"), CharKeyHash("grunt_m_11"),
    CharKeyHash("grunt_m_12"), CharKeyHash("grunt_m_13"), CharKeyHash("grunt_m_14"), CharKeyHash("grunt_m_15"),
    CharKeyHash("grunt_m_16"), CharKeyHash("grunt_m_17"), CharKeyHash("grunt_m_18"), CharKeyHash("grunt_m_19"),
    CharKeyHash("grunt_m_20"), CharKeyHash("grunt_m_21"), CharKeyHash("grunt_m_22"), CharKeyHash("grunt_m_23"),
}};

constexpr std::array<uint32_t, kCharGruntFemalePoolSize> kGruntFemalePoolHashes{{
    CharKeyHash("grunt_f_00"), CharKeyHash("grunt_f_01"), CharKeyHash("grunt_f_02"), CharKeyHash("grunt_f_03"),
    CharKeyHash("grunt_f_04"), CharKeyHash("grunt_f_05"), CharKeyHash("grunt_f_06"), CharKeyHash("grunt_f_07"),
}};

using Y2kItemRenderFn = HRESULT(__thiscall*)(void* item);
using C3dNodeRenderFn = HRESULT(__thiscall*)(void* node);
using C3dNodeDtorFn = void(__thiscall*)(void* node);
using C3dNodeAnimEvaluateFn = void(__thiscall*)(void* anim, uint32_t timeMs);

struct CharSuppressTlsState {
    bool suppress = false;
    bool tagOnly = false;
    const void* weaponSocket1 = nullptr;
    const void* weaponSocket2 = nullptr;
};

thread_local CharSuppressTlsState t_suppressState{};

struct ActiveCharSocketEntry {
    uint64_t entityKey = 0u;
    uint32_t rigId = 0u;
    uint32_t animStemHash = 0u;
    uint32_t animFps = 10u;
    uint32_t socketId = 0u;
};

struct EntitySocketPair {
    const void* socket1 = nullptr;
    const void* socket2 = nullptr;
};

// Pure POD struct populated inside SEH-guarded reader (no C++ destructors inside __try).
struct ExtractedCharRenderData {
    uint64_t entityKey = 0u;
    uint32_t objectId = 0u;
    uint32_t rigId = 0u;
    uint32_t animTimeMs = 0u;
    uint32_t animFps = 10u;
    uint32_t animStemLen = 0u;
    char animStemBuf[128]{};
    float worldMatrix[16]{};
    uint32_t bodyTexId = 0xFFFFFFFFu;
    uint32_t headTexId = 0xFFFFFFFFu;
    uint32_t beretTexId = 0xFFFFFFFFu;
    uint32_t longhairTexId = 0xFFFFFFFFu;
    uint32_t beardTexId = 0xFFFFFFFFu;
    bool showBerret = false;
    bool showLonghair = false;
    bool showBeard = false;
    bool hasNvg = false;
    int32_t hitPoints = 1;
    uint8_t deadFlag = 0u;
    float fadeAlpha = 1.0f;
    uint32_t tintRgb = 0xFFFFFFFFu;
    void* weaponSocket1 = nullptr;
    void* weaponSocket2 = nullptr;
};

std::atomic<bool> g_installed{false};
std::atomic<uintptr_t> g_charTexTableAddr{0u};

void* g_y2kItemRenderTarget = nullptr;
void* g_c3dNodeRenderTarget = nullptr;
void* g_c3dNodeDtorTarget = nullptr;
void* g_c3dNodeAnimEvalTarget = nullptr;

std::atomic<Y2kItemRenderFn> g_origY2kItemRender{nullptr};
std::atomic<C3dNodeRenderFn> g_origC3dNodeRender{nullptr};
std::atomic<C3dNodeDtorFn> g_origC3dNodeDtor{nullptr};
std::atomic<C3dNodeAnimEvaluateFn> g_origC3dNodeAnimEval{nullptr};

std::mutex g_socketMapMutex;
std::unordered_map<const void*, ActiveCharSocketEntry> g_socketNodeMap;
std::unordered_map<uint64_t, EntitySocketPair> g_entitySocketsMap;
std::atomic<uint32_t> g_socketMapCount{0u};

std::mutex g_frameClockMutex;
SkinnedCharFrameClock g_frameClock{};
int64_t g_qpcFreq = 0;
std::atomic<uint32_t> g_lastObservedSceneMode{static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown)};

template <typename T>
T ReadPodField(const uint8_t* base, size_t offset) noexcept {
    T val{};
    std::memcpy(&val, base + offset, sizeof(T));
    return val;
}

bool AllFiniteMatrix16(const float m[16]) noexcept {
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m[i])) {
            return false;
        }
    }
    return true;
}

bool HasValidLodSpanLocal(const ObjectLodEntry* begin, const ObjectLodEntry* end) noexcept {
    if (!begin || !end || end <= begin) {
        return false;
    }
    const uintptr_t beginAddr = reinterpret_cast<uintptr_t>(begin);
    const uintptr_t endAddr = reinterpret_cast<uintptr_t>(end);
    const uintptr_t span = endAddr - beginAddr;
    if ((span % sizeof(ObjectLodEntry)) != 0u) {
        return false;
    }
    const size_t count = static_cast<size_t>(span / sizeof(ObjectLodEntry));
    return count >= 1u && count <= 32u;
}

bool IsBareGenericMaleHeadStem(std::string_view stem) noexcept {
    if (stem.size() != 11u) {
        return false;
    }
    if (stem.compare(0u, 9u, "head_man_") != 0) {
        return false;
    }
    const char group = stem[9u];
    const char variant = stem[10u];
    return (group == '1' || group == '2') && (variant >= 'a' && variant <= 'd');
}

bool IsBareGenericFemaleHeadStem(std::string_view stem) noexcept {
    if (stem.size() != 13u) {
        return false;
    }
    if (stem.compare(0u, 11u, "head_woman_") != 0) {
        return false;
    }
    if (stem[11u] != '1') {
        return false;
    }
    const char variant = stem[12u];
    return variant == 'a' || variant == 'b' || variant == 'c' || variant == 'e' || variant == 'f';
}

bool ExtractCharRenderDataUnchecked(const void* item, ExtractedCharRenderData& out) noexcept {
    if (!item) {
        return false;
    }

    const auto* const itemBytes = static_cast<const uint8_t*>(item);
    const void* const owner = ReadPodField<const void*>(itemBytes, kY2kItemOwnerOffset);
    if (!owner) {
        return false;
    }

    const auto* const ownerBytes = static_cast<const uint8_t*>(owner);
    const uint32_t classType = ReadPodField<uint32_t>(ownerBytes, kCharClassTypeOffset);
    if (classType != kCharClassTypeCharacter) {
        return false;
    }

    const uint32_t typeId = ReadPodField<uint32_t>(ownerBytes, kCharTypeIdOffset);
    const auto mappedRig = MapCharTypeIdToRigId(typeId);
    if (!mappedRig) {
        return false;
    }

    const void* rootNode = ReadPodField<const void*>(itemBytes, kY2kItemForcedMeshOffset);
    float lodAlpha = 1.0f;
    if (!rootNode) {
        const auto* const lodBegin = ReadPodField<const ObjectLodEntry*>(itemBytes, kY2kItemLodBeginOffset);
        const auto* const lodEnd = ReadPodField<const ObjectLodEntry*>(itemBytes, kY2kItemLodEndOffset);
        if (HasValidLodSpanLocal(lodBegin, lodEnd)) {
            const float cameraDist = ReadPodField<float>(itemBytes, kY2kItemCameraDistOffset);
            const float outerMaxDist = (lodEnd - 1)->maxDist;
            if (std::isfinite(cameraDist) && std::isfinite(outerMaxDist) && cameraDist > outerMaxDist) {
                return false;
            }
            rootNode = lodBegin->mesh;
            lodAlpha = ComputeObjectRenderLodFadeAlpha(cameraDist, outerMaxDist);
        }
    }
    if (!rootNode) {
        rootNode = ReadPodField<const void*>(ownerBytes, kCharRootNodeOffset);
    }
    if (!rootNode) {
        return false;
    }

    float itemFadeAlpha = ReadPodField<float>(itemBytes, kY2kItemFadeAlphaOffset);
    if (!std::isfinite(itemFadeAlpha)) {
        itemFadeAlpha = 1.0f;
    }
    const float effectiveAlpha = std::clamp(itemFadeAlpha * lodAlpha, 0.0f, 1.0f);
    if (effectiveAlpha <= 0.0001f) {
        return false;
    }

    const auto* const rootBytes = static_cast<const uint8_t*>(rootNode);
    std::memcpy(out.worldMatrix, rootBytes + kC3dNodeLocalMatrixOffset, sizeof(out.worldMatrix));
    if (!AllFiniteMatrix16(out.worldMatrix)) {
        return false;
    }

    out.entityKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(owner));
    out.objectId = ReadPodField<uint32_t>(ownerBytes, kCharObjectIdOffset);
    out.rigId = *mappedRig;
    out.animTimeMs = ReadPodField<uint32_t>(rootBytes, kC3dNodeTargetAnimTimeOffset);
    out.animFps = 10u;
    out.animStemLen = 0u;
    out.animStemBuf[0] = '\0';

    const void* const animObj = ReadPodField<const void*>(ownerBytes, kCharAnimObjectOffset);
    if (animObj) {
        const auto* const animObjBytes = static_cast<const uint8_t*>(animObj);
        const void* const animData = ReadPodField<const void*>(animObjBytes, kAnimObjAnimDataOffset);
        if (animData) {
            const auto* const animDataBytes = static_cast<const uint8_t*>(animData);
            const uintptr_t entriesBegin = ReadPodField<uintptr_t>(animDataBytes, kAnimDataEntriesBeginOffset);
            const uintptr_t entriesEnd = ReadPodField<uintptr_t>(animDataBytes, kAnimDataEntriesEndOffset);
            if (entriesBegin != 0u && entriesEnd > entriesBegin) {
                const uintptr_t span = entriesEnd - entriesBegin;
                if ((span % kAnimDataEntryStride) == 0u) {
                    const size_t entryCount = static_cast<size_t>(span / kAnimDataEntryStride);
                    if (entryCount > 0u && entryCount <= kMaxAnimDataEntries) {
                        uint32_t animId = ReadPodField<uint32_t>(ownerBytes, kCharActiveAnimIdOffset);
                        if (animId >= entryCount) {
                            animId = ReadPodField<uint32_t>(animObjBytes, kAnimObjActiveAnimIdOffset);
                        }
                        if (animId < entryCount) {
                            const auto* const entryBytes =
                                reinterpret_cast<const uint8_t*>(entriesBegin + static_cast<uintptr_t>(animId) * kAnimDataEntryStride);
                            const uint32_t entryFps = ReadPodField<uint32_t>(entryBytes, kAnimDataEntryFpsOffset);
                            if (entryFps > 0u && entryFps <= 120u) {
                                out.animFps = entryFps;
                            }
                            const char* const stemPtr = ReadPodField<const char*>(entryBytes, kAnimDataEntryStemPtrOffset);
                            const uint32_t stemLen = ReadPodField<uint32_t>(entryBytes, kAnimDataEntryStemLenOffset);
                            if (stemPtr && stemLen > 0u && stemLen < sizeof(out.animStemBuf)) {
                                std::memcpy(out.animStemBuf, stemPtr, stemLen);
                                out.animStemBuf[stemLen] = '\0';
                                out.animStemLen = stemLen;
                            }
                        }
                    }
                }
            }
        }
    }

    out.longhairTexId = ReadPodField<uint32_t>(ownerBytes, kCharLonghairTexIdOffset);
    out.bodyTexId = ReadPodField<uint32_t>(ownerBytes, kCharBodyTexIdOffset);
    out.beretTexId = ReadPodField<uint32_t>(ownerBytes, kCharBerretTexIdOffset);
    out.headTexId = ReadPodField<uint32_t>(ownerBytes, kCharHeadTexIdOffset);
    out.beardTexId = ReadPodField<uint32_t>(ownerBytes, kCharBeardTexIdOffset);

    out.showBeard = (ReadPodField<uint8_t>(ownerBytes, kCharShowBeardOffset) != 0u);
    out.showLonghair = (ReadPodField<uint8_t>(ownerBytes, kCharShowLonghairOffset) != 0u);
    out.showBerret = (ReadPodField<uint8_t>(ownerBytes, kCharShowBerretOffset) != 0u);

    const void* const rpgChar = ReadPodField<const void*>(ownerBytes, kCharRpgCharOffset);
    if (rpgChar) {
        const auto* const rpgBytes = static_cast<const uint8_t*>(rpgChar);
        out.hasNvg = (ReadPodField<int32_t>(rpgBytes, kCharRpgNvgOffset) > 0);
    } else {
        out.hasNvg = false;
    }

    out.hitPoints = ReadPodField<int32_t>(ownerBytes, kCharHitPointsOffset);
    out.deadFlag = ReadPodField<uint8_t>(ownerBytes, kCharDeadFlagOffset);
    out.weaponSocket1 = ReadPodField<void*>(ownerBytes, kCharSocketDmyw001Offset);
    out.weaponSocket2 = ReadPodField<void*>(ownerBytes, kCharSocketDmyw002Offset);

    const uint32_t itemFlags = ReadPodField<uint32_t>(itemBytes, kY2kItemFlagsOffset);
    const uint32_t rawTint = ReadPodField<uint32_t>(itemBytes, kY2kItemTintRgbOffset);
    out.tintRgb = ResolveCharTintRgb(itemFlags, rawTint);
    out.fadeAlpha = effectiveAlpha;
    return true;
}

bool SafeExtractCharRenderData(const void* item, ExtractedCharRenderData& out) noexcept {
    __try {
        return ExtractCharRenderDataUnchecked(item, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

size_t SafeReadCharTexRelPath(uintptr_t tableAddr, uint32_t texId, char outBuf[kCharTexRelPathMaxBytes]) noexcept {
    if (tableAddr == 0u || texId >= sig::kCharTexTableEntryCount || !outBuf) {
        return 0u;
    }
    outBuf[0] = '\0';
    __try {
        const auto* const src = reinterpret_cast<const char*>(
            tableAddr + static_cast<uintptr_t>(texId) * sig::kCharTexTableEntryStride);
        size_t len = 0u;
        while (len + 1u < kCharTexRelPathMaxBytes && src[len] != '\0') {
            outBuf[len] = src[len];
            ++len;
        }
        outBuf[len] = '\0';
        return len;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outBuf[0] = '\0';
        return 0u;
    }
}

bool SafeWriteNodeLocalMatrix(void* node, const float mat16[16]) noexcept {
    if (!node || !mat16) {
        return false;
    }
    __try {
        auto* const nodeBytes = static_cast<uint8_t*>(node);
        std::memcpy(nodeBytes + kC3dNodeLocalMatrixOffset, mat16, 16u * sizeof(float));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeInvalidateNodeEvalTime(void* node) noexcept {
    if (!node) {
        return false;
    }
    __try {
        auto* const nodeBytes = static_cast<uint8_t*>(node);
        const uint32_t invalid = kC3dNodeInvalidateEvalTime;
        std::memcpy(nodeBytes + kC3dNodeLastEvalTimeOffset, &invalid, sizeof(invalid));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeVerifyWeaponSocketNodeName(const void* node, uint32_t socketId) noexcept {
    if (!node) {
        return false;
    }
    char prefixBuf[8]{};
    __try {
        const auto* const nodeBytes = static_cast<const uint8_t*>(node);
        const char* const namePtr = ReadPodField<const char*>(nodeBytes, kC3dNodeNamePtrOffset);
        const uint32_t nameLen = ReadPodField<uint32_t>(nodeBytes, kC3dNodeNameLenOffset);
        if (!namePtr || nameLen < sizeof(prefixBuf) || nameLen > 128u) {
            return false;
        }
        std::memcpy(prefixBuf, namePtr, sizeof(prefixBuf));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return IsExpectedWeaponSocketNodeName(std::string_view(prefixBuf, sizeof(prefixBuf)), socketId);
}

uint32_t LookupCharTexKeyHash(uintptr_t tableAddr, uint32_t texId) noexcept {
    char relPath[kCharTexRelPathMaxBytes]{};
    const size_t len = SafeReadCharTexRelPath(tableAddr, texId, relPath);
    if (len == 0u) {
        return 0u;
    }
    return CharKeyHash(std::string_view(relPath, len));
}

uint32_t LookupCharHeadKeyHash(uintptr_t tableAddr, uint32_t headTexId, uint32_t objectId) noexcept {
    char relPath[kCharTexRelPathMaxBytes]{};
    const size_t len = SafeReadCharTexRelPath(tableAddr, headTexId, relPath);
    if (len == 0u) {
        return 0u;
    }
    return ResolveCharacterHeadHash(std::string_view(relPath, len), objectId);
}

float SampleCurrentFrameDeltaSec() noexcept {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    std::lock_guard<std::mutex> lock(g_frameClockMutex);
    if (g_qpcFreq <= 0) {
        LARGE_INTEGER freq{};
        if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
            g_qpcFreq = freq.QuadPart;
        }
    }
    return g_frameClock.GetFrameDeltaSec(now.QuadPart, g_qpcFreq);
}

void CheckSceneModeTransition(dx7_bridge::SceneMode currentMode) noexcept {
    const uint32_t curRaw = static_cast<uint32_t>(currentMode);
    if (currentMode == dx7_bridge::SceneMode::Unknown) {
        return;
    }
    const uint32_t prevRaw = g_lastObservedSceneMode.exchange(curRaw, std::memory_order_acq_rel);
    if (prevRaw != static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown) && prevRaw != curRaw) {
        ClearSkinnedCharSocketCache();
    }
}

void RegisterEntitySockets(
    uint64_t entityKey,
    const void* socket1,
    const ActiveCharSocketEntry* entry1,
    const void* socket2,
    const ActiveCharSocketEntry* entry2
) noexcept {
    try {
        std::lock_guard<std::mutex> lock(g_socketMapMutex);
        auto pairIt = g_entitySocketsMap.find(entityKey);
        if (pairIt != g_entitySocketsMap.end()) {
            const EntitySocketPair prev = pairIt->second;
            if (prev.socket1 && prev.socket1 != socket1 && prev.socket1 != socket2) {
                g_socketNodeMap.erase(prev.socket1);
            }
            if (prev.socket2 && prev.socket2 != socket1 && prev.socket2 != socket2) {
                g_socketNodeMap.erase(prev.socket2);
            }
        }

        const void* active1 = nullptr;
        if (socket1 && entry1) {
            g_socketNodeMap[socket1] = *entry1;
            active1 = socket1;
        } else if (socket1) {
            g_socketNodeMap.erase(socket1);
        }

        const void* active2 = nullptr;
        if (socket2 && entry2) {
            g_socketNodeMap[socket2] = *entry2;
            active2 = socket2;
        } else if (socket2) {
            g_socketNodeMap.erase(socket2);
        }

        if (active1 || active2) {
            g_entitySocketsMap[entityKey] = EntitySocketPair{active1, active2};
        } else if (pairIt != g_entitySocketsMap.end()) {
            g_entitySocketsMap.erase(pairIt);
        }

        g_socketMapCount.store(static_cast<uint32_t>(g_socketNodeMap.size()), std::memory_order_release);
    } catch (...) {
    }
}

bool EraseSocketAndCheckWasRegistered(const void* socketNode) noexcept {
    if (!socketNode) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_socketMapMutex);
    const auto it = g_socketNodeMap.find(socketNode);
    if (it == g_socketNodeMap.end()) {
        return false;
    }
    const uint64_t entityKey = it->second.entityKey;
    g_socketNodeMap.erase(it);

    const auto pairIt = g_entitySocketsMap.find(entityKey);
    if (pairIt != g_entitySocketsMap.end()) {
        if (pairIt->second.socket1 == socketNode) {
            pairIt->second.socket1 = nullptr;
        }
        if (pairIt->second.socket2 == socketNode) {
            pairIt->second.socket2 = nullptr;
        }
        if (!pairIt->second.socket1 && !pairIt->second.socket2) {
            g_entitySocketsMap.erase(pairIt);
        }
    }

    g_socketMapCount.store(static_cast<uint32_t>(g_socketNodeMap.size()), std::memory_order_release);
    return true;
}

void RestoreVanillaSocketsIfOverridden(
    uint64_t entityKey,
    void* socket1,
    void* socket2
) noexcept {
    if (g_socketMapCount.load(std::memory_order_acquire) == 0u) {
        return;
    }

    bool invalidate1 = false;
    bool invalidate2 = false;
    {
        std::lock_guard<std::mutex> lock(g_socketMapMutex);
        if (socket1 && g_socketNodeMap.erase(socket1) > 0u) {
            invalidate1 = true;
        }
        if (socket2 && g_socketNodeMap.erase(socket2) > 0u) {
            invalidate2 = true;
        }
        const auto pairIt = g_entitySocketsMap.find(entityKey);
        if (pairIt != g_entitySocketsMap.end()) {
            const EntitySocketPair prev = pairIt->second;
            if (prev.socket1 && prev.socket1 != socket1 && prev.socket1 != socket2) {
                g_socketNodeMap.erase(prev.socket1);
            }
            if (prev.socket2 && prev.socket2 != socket1 && prev.socket2 != socket2) {
                g_socketNodeMap.erase(prev.socket2);
            }
            g_entitySocketsMap.erase(pairIt);
        }
        g_socketMapCount.store(static_cast<uint32_t>(g_socketNodeMap.size()), std::memory_order_release);
    }

    if (invalidate1) {
        SafeInvalidateNodeEvalTime(socket1);
    }
    if (invalidate2) {
        SafeInvalidateNodeEvalTime(socket2);
    }
}

bool LookupActiveCharSocket(const void* socketNode, ActiveCharSocketEntry& outEntry) noexcept {
    if (!socketNode) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_socketMapMutex);
    const auto it = g_socketNodeMap.find(socketNode);
    if (it == g_socketNodeMap.end()) {
        return false;
    }
    outEntry = it->second;
    return true;
}

HRESULT __fastcall HookedY2kItemRender(void* item, void* /*edx*/) {
    Y2kItemRenderFn orig = g_origY2kItemRender.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    ExtractedCharRenderData extracted{};
    if (!SafeExtractCharRenderData(item, extracted)) {
        return orig(item);
    }

    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();
    CheckSceneModeTransition(bridge.CurrentSceneMode());

    const uintptr_t texTableAddr = g_charTexTableAddr.load(std::memory_order_acquire);

    CharAppearanceInputs appIn{};
    appIn.rigId = extracted.rigId;
    appIn.showBerret = extracted.showBerret;
    appIn.showLonghair = extracted.showLonghair;
    appIn.showBeard = extracted.showBeard;
    appIn.hasNvg = extracted.hasNvg;
    appIn.hitPoints = extracted.hitPoints;
    appIn.deadFlag = extracted.deadFlag;
    const uint32_t attachFlags = BuildCharAttachFlags(appIn);

    BwSkinnedCharDrawDesc desc{};
    desc.structSize = sizeof(BwSkinnedCharDrawDesc);
    desc.reserved0 = 0u;
    desc.entityKey = extracted.entityKey;
    desc.rigId = extracted.rigId;
    desc.animStemHash = (extracted.animStemLen > 0u)
        ? CharKeyHash(std::string_view(extracted.animStemBuf, extracted.animStemLen))
        : 0u;
    desc.floatFrame = ComputeCharFloatFrame(extracted.animTimeMs, extracted.animFps);
    desc.deltaSec = SampleCurrentFrameDeltaSec();
    std::memcpy(desc.worldMatrix, extracted.worldMatrix, sizeof(desc.worldMatrix));
    desc.bodyTexHash = LookupCharTexKeyHash(texTableAddr, extracted.bodyTexId);
    desc.headTexHash = LookupCharHeadKeyHash(texTableAddr, extracted.headTexId, extracted.objectId);
    desc.beretTexHash = ((attachFlags & BW_CHAR_ATTACH_BERET) != 0u)
        ? LookupCharTexKeyHash(texTableAddr, extracted.beretTexId)
        : 0u;
    desc.hairTexHash = ((attachFlags & BW_CHAR_ATTACH_LONGHAIR) != 0u)
        ? LookupCharTexKeyHash(texTableAddr, extracted.longhairTexId)
        : 0u;
    desc.beardTexHash = ((attachFlags & BW_CHAR_ATTACH_BEARD) != 0u)
        ? LookupCharTexKeyHash(texTableAddr, extracted.beardTexId)
        : 0u;
    desc.attachFlags = attachFlags;
    desc.fadeAlpha = extracted.fadeAlpha;
    desc.tintRgb = extracted.tintRgb;

    if (!bridge.SubmitSkinnedChar(&desc)) {
        RestoreVanillaSocketsIfOverridden(
            extracted.entityKey,
            extracted.weaponSocket1,
            extracted.weaponSocket2
        );
        return orig(item);
    }

    ActiveCharSocketEntry entry1{};
    bool hasEntry1 = false;
    if (extracted.weaponSocket1) {
        float mat1[16]{};
        if (bridge.EvalCharSocket(
                desc.entityKey,
                desc.rigId,
                desc.animStemHash,
                desc.floatFrame,
                static_cast<uint32_t>(BwCharSocketId::WeaponRight),
                mat1) &&
            AllFiniteMatrix16(mat1)) {
            SafeWriteNodeLocalMatrix(extracted.weaponSocket1, mat1);
            entry1.entityKey = desc.entityKey;
            entry1.rigId = desc.rigId;
            entry1.animStemHash = desc.animStemHash;
            entry1.animFps = extracted.animFps;
            entry1.socketId = static_cast<uint32_t>(BwCharSocketId::WeaponRight);
            hasEntry1 = true;
        } else if (EraseSocketAndCheckWasRegistered(extracted.weaponSocket1)) {
            SafeInvalidateNodeEvalTime(extracted.weaponSocket1);
        }
    }

    ActiveCharSocketEntry entry2{};
    bool hasEntry2 = false;
    if (extracted.weaponSocket2) {
        float mat2[16]{};
        if (bridge.EvalCharSocket(
                desc.entityKey,
                desc.rigId,
                desc.animStemHash,
                desc.floatFrame,
                static_cast<uint32_t>(BwCharSocketId::WeaponLeft),
                mat2) &&
            AllFiniteMatrix16(mat2)) {
            SafeWriteNodeLocalMatrix(extracted.weaponSocket2, mat2);
            entry2.entityKey = desc.entityKey;
            entry2.rigId = desc.rigId;
            entry2.animStemHash = desc.animStemHash;
            entry2.animFps = extracted.animFps;
            entry2.socketId = static_cast<uint32_t>(BwCharSocketId::WeaponLeft);
            hasEntry2 = true;
        } else if (EraseSocketAndCheckWasRegistered(extracted.weaponSocket2)) {
            SafeInvalidateNodeEvalTime(extracted.weaponSocket2);
        }
    }

    RegisterEntitySockets(
        desc.entityKey,
        extracted.weaponSocket1,
        hasEntry1 ? &entry1 : nullptr,
        extracted.weaponSocket2,
        hasEntry2 ? &entry2 : nullptr
    );

    const bool tagInsteadOfSuppress = bridge.IsDualPassRecording();
    ScopedCharVanillaMeshSuppress suppressScope(
        extracted.weaponSocket1,
        extracted.weaponSocket2,
        tagInsteadOfSuppress
    );
    return orig(item);
}

HRESULT __fastcall HookedC3dNodeRender(void* node, void* /*edx*/) {
    C3dNodeRenderFn orig = g_origC3dNodeRender.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    if (!IsCharVanillaMeshSuppressed() && !IsCharVanillaMeshTagging()) {
        return orig(node);
    }
    if (IsCurrentCharWeaponSocketNode(node)) {
        ScopedCharVanillaMeshUnsuppress unsuppress;
        return orig(node);
    }
    return orig(node);
}

void __fastcall HookedC3dNodeDtor(void* node, void* /*edx*/) {
    if (node && g_socketMapCount.load(std::memory_order_acquire) != 0u) {
        (void)EraseSocketAndCheckWasRegistered(node);
    }
    C3dNodeDtorFn orig = g_origC3dNodeDtor.load(std::memory_order_acquire);
    if (orig) {
        orig(node);
    }
}

void __fastcall HookedC3dNodeAnimEvaluate(void* anim, void* /*edx*/, uint32_t animTimeMs) {
    C3dNodeAnimEvaluateFn orig = g_origC3dNodeAnimEval.load(std::memory_order_acquire);
    if (orig) {
        orig(anim, animTimeMs);
    }
    if (!anim || g_socketMapCount.load(std::memory_order_acquire) == 0u) {
        return;
    }

    void* const node = static_cast<uint8_t*>(anim) - kC3dNodeAnimMemberOffset;
    ActiveCharSocketEntry entry{};
    if (!LookupActiveCharSocket(node, entry)) {
        return;
    }
    if (!SafeVerifyWeaponSocketNodeName(node, entry.socketId)) {
        (void)EraseSocketAndCheckWasRegistered(node);
        return;
    }

    const float floatFrame = ComputeCharFloatFrame(animTimeMs, entry.animFps);
    float sockMat[16]{};
    if (GetRenderPassBridgeClient().EvalCharSocket(
            entry.entityKey,
            entry.rigId,
            entry.animStemHash,
            floatFrame,
            entry.socketId,
            sockMat) &&
        AllFiniteMatrix16(sockMat)) {
        SafeWriteNodeLocalMatrix(node, sockMat);
    } else {
        // Stage 8 override is no longer active; leave the vanilla matrix written by orig() intact.
        (void)EraseSocketAndCheckWasRegistered(node);
    }
}

void OnMissionLifecycleChangedSkinnedChar(void* previousMission, void* currentMission) {
    if (!g_installed.load(std::memory_order_acquire)) {
        return;
    }
    if (previousMission != currentMission) {
        ClearSkinnedCharSocketCache();
    }
}

void OnPreWorldGeometryEndSkinnedChar(dx7_bridge::SceneMode mode) noexcept {
    if (!g_installed.load(std::memory_order_acquire)) {
        return;
    }
    CheckSceneModeTransition(mode);
    std::lock_guard<std::mutex> lock(g_frameClockMutex);
    g_frameClock.MarkNewFrame();
}

} // namespace

uint32_t ResolveCharacterHeadHash(std::string_view headRelPath, uint32_t objectId) noexcept {
    const std::string stem = NormalizeCharKey(headRelPath);
    if (stem.empty()) {
        return 0u;
    }
    if (IsBareGenericMaleHeadStem(stem)) {
        const uint32_t idx = MixCharObjectId32(objectId) % kCharGruntMalePoolSize;
        return kGruntMalePoolHashes[idx];
    }
    if (IsBareGenericFemaleHeadStem(stem)) {
        const uint32_t idx = MixCharObjectId32(objectId) % kCharGruntFemalePoolSize;
        return kGruntFemalePoolHashes[idx];
    }
    return CharKeyHash(headRelPath);
}

uint32_t BuildCharAttachFlags(const CharAppearanceInputs& in) noexcept {
    uint32_t flags = 0u;
    switch (in.rigId) {
        case static_cast<uint32_t>(BwCharRigId::ConMann):
            if (in.showBerret) flags |= BW_CHAR_ATTACH_BERET;
            if (in.showBeard)  flags |= BW_CHAR_ATTACH_BEARD;
            if (in.hasNvg)     flags |= BW_CHAR_ATTACH_NVG;
            break;
        case static_cast<uint32_t>(BwCharRigId::ConFrau):
            if (in.showBerret)   flags |= BW_CHAR_ATTACH_BERET;
            if (in.showLonghair) flags |= BW_CHAR_ATTACH_LONGHAIR;
            if (in.hasNvg)       flags |= BW_CHAR_ATTACH_NVG;
            break;
        case static_cast<uint32_t>(BwCharRigId::NitroMan):
            flags |= BW_CHAR_ATTACH_COAT;
            flags |= BW_CHAR_ATTACH_GLASSES;
            if (in.showBerret) flags |= BW_CHAR_ATTACH_BERET;
            if (in.showBeard)  flags |= BW_CHAR_ATTACH_BEARD;
            break;
        case static_cast<uint32_t>(BwCharRigId::Monk):
            flags |= BW_CHAR_ATTACH_COWL;
            break;
        case static_cast<uint32_t>(BwCharRigId::UnbornKnight):
        default:
            break;
    }
    if (in.hitPoints <= 0 || in.deadFlag != 0u) {
        flags |= BW_CHAR_ATTACH_DEAD;
    }
    return flags;
}

bool IsExpectedWeaponSocketNodeName(std::string_view nodeName, uint32_t socketId) noexcept {
    const char* expectedPrefix = nullptr;
    if (socketId == static_cast<uint32_t>(BwCharSocketId::WeaponRight)) {
        expectedPrefix = "dmyw_001";
    } else if (socketId == static_cast<uint32_t>(BwCharSocketId::WeaponLeft)) {
        expectedPrefix = "dmyw_002";
    } else {
        return false;
    }

    constexpr size_t kPrefixLen = 8u;
    if (nodeName.size() < kPrefixLen) {
        return false;
    }
    for (size_t i = 0u; i < kPrefixLen; ++i) {
        unsigned char c = static_cast<unsigned char>(nodeName[i]);
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<unsigned char>(c - 'A' + 'a');
        }
        if (c != static_cast<unsigned char>(expectedPrefix[i])) {
            return false;
        }
    }
    return true;
}

void SkinnedCharFrameClock::MarkNewFrame() noexcept {
    newFramePending_ = true;
}

void SkinnedCharFrameClock::Reset() noexcept {
    hasPrevTicks_ = false;
    newFramePending_ = true;
    prevTicks_ = 0;
    currentDeltaSec_ = 0.0f;
}

float SkinnedCharFrameClock::GetFrameDeltaSec(int64_t nowTicks, int64_t ticksPerSec) noexcept {
    if (!newFramePending_) {
        return currentDeltaSec_;
    }
    newFramePending_ = false;
    if (ticksPerSec <= 0) {
        currentDeltaSec_ = 0.0f;
        return currentDeltaSec_;
    }
    if (!hasPrevTicks_) {
        hasPrevTicks_ = true;
        prevTicks_ = nowTicks;
        currentDeltaSec_ = 0.0f;
        return currentDeltaSec_;
    }
    const int64_t deltaTicks = nowTicks - prevTicks_;
    prevTicks_ = nowTicks;
    if (deltaTicks <= 0) {
        currentDeltaSec_ = 0.0f;
        return currentDeltaSec_;
    }
    const double dtSec = static_cast<double>(deltaTicks) / static_cast<double>(ticksPerSec);
    if (!std::isfinite(dtSec) || dtSec <= 0.0) {
        currentDeltaSec_ = 0.0f;
        return currentDeltaSec_;
    }
    currentDeltaSec_ = static_cast<float>(std::clamp(dtSec, 0.0, static_cast<double>(kCharMaxFrameDeltaSec)));
    return currentDeltaSec_;
}

bool IsCharVanillaMeshSuppressed() noexcept {
    return t_suppressState.suppress;
}

bool IsCharVanillaMeshTagging() noexcept {
    return t_suppressState.tagOnly;
}

bool IsCurrentCharWeaponSocketNode(const void* node) noexcept {
    return node != nullptr &&
           (node == t_suppressState.weaponSocket1 || node == t_suppressState.weaponSocket2);
}

ScopedCharVanillaMeshSuppress::ScopedCharVanillaMeshSuppress(
    const void* weaponSocket1,
    const void* weaponSocket2,
    bool tagInsteadOfSuppress
) noexcept
    : prevSuppress_(t_suppressState.suppress),
      prevTagOnly_(t_suppressState.tagOnly),
      prevSocket1_(t_suppressState.weaponSocket1),
      prevSocket2_(t_suppressState.weaponSocket2) {
    t_suppressState.suppress = !tagInsteadOfSuppress;
    t_suppressState.tagOnly = tagInsteadOfSuppress;
    t_suppressState.weaponSocket1 = weaponSocket1;
    t_suppressState.weaponSocket2 = weaponSocket2;
}

ScopedCharVanillaMeshSuppress::~ScopedCharVanillaMeshSuppress() noexcept {
    t_suppressState.suppress = prevSuppress_;
    t_suppressState.tagOnly = prevTagOnly_;
    t_suppressState.weaponSocket1 = prevSocket1_;
    t_suppressState.weaponSocket2 = prevSocket2_;
}

ScopedCharVanillaMeshUnsuppress::ScopedCharVanillaMeshUnsuppress() noexcept
    : prevSuppress_(t_suppressState.suppress),
      prevTagOnly_(t_suppressState.tagOnly) {
    t_suppressState.suppress = false;
    t_suppressState.tagOnly = false;
}

ScopedCharVanillaMeshUnsuppress::~ScopedCharVanillaMeshUnsuppress() noexcept {
    t_suppressState.suppress = prevSuppress_;
    t_suppressState.tagOnly = prevTagOnly_;
}

void ClearSkinnedCharSocketCache() noexcept {
    {
        std::lock_guard<std::mutex> lock(g_socketMapMutex);
        g_socketNodeMap.clear();
        g_entitySocketsMap.clear();
        g_socketMapCount.store(0u, std::memory_order_release);
    }
    {
        std::lock_guard<std::mutex> lock(g_frameClockMutex);
        g_frameClock.Reset();
    }
}

bool InstallSkinnedCharPatch(const Config& cfg) {
    if (!cfg.enabled) {
        return false;
    }
    if (!cfg.graphics.hdContent) {
        BW_LOG_INFO("SkinnedChar: skipping install because [Graphics] HdContent=0.");
        return false;
    }

    if (!IsPbrBridgeInstalled()) {
        BW_LOG_WARN("SkinnedChar: skipping install because PbrBridge Mesh::Render hook is not active.");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto itemRenderAddr =
        ScanModuleSectionUnique(exeBase, sig::kY2kItemRender.section, sig::kY2kItemRender.pattern);
    const auto nodeRenderAddr =
        ScanModuleSectionUnique(exeBase, sig::kC3dNodeRender.section, sig::kC3dNodeRender.pattern);
    const auto nodeDtorAddr =
        ScanModuleSectionUnique(exeBase, sig::kC3dNodeDtor.section, sig::kC3dNodeDtor.pattern);
    const auto nodeAnimEvalAddr =
        ScanModuleSectionUnique(exeBase, sig::kC3dNodeAnimEvaluate.section, sig::kC3dNodeAnimEvaluate.pattern);
    const auto charTexLoadAddr =
        ScanModuleSectionUnique(exeBase, sig::kCharTexLoadTexture.section, sig::kCharTexLoadTexture.pattern);

    uintptr_t resolvedTexTable = 0u;
    const auto dataSection = FindModuleSection(exeBase, ".data");
    if (charTexLoadAddr && dataSection) {
        const auto decodedTableVa = sig::DecodeCharTexTableVa(
            reinterpret_cast<const uint8_t*>(*charTexLoadAddr),
            sig::kCharTexLoadTextureTableDispOffset + sizeof(uint32_t)
        );
        const uintptr_t dataStart = reinterpret_cast<uintptr_t>(dataSection->start);
        const uintptr_t dataEnd = dataStart + dataSection->size;
        const size_t tableBytes =
            static_cast<size_t>(sig::kCharTexTableEntryCount) * static_cast<size_t>(sig::kCharTexTableEntryStride);
        if (decodedTableVa &&
            dataEnd >= dataStart &&
            static_cast<uintptr_t>(*decodedTableVa) >= dataStart &&
            static_cast<uintptr_t>(*decodedTableVa) + tableBytes <= dataEnd) {
            resolvedTexTable = static_cast<uintptr_t>(*decodedTableVa);
        }
    }

    if (!itemRenderAddr || !nodeRenderAddr || !nodeDtorAddr || !nodeAnimEvalAddr || resolvedTexTable == 0u) {
        BW_LOG_WARN(
            "SkinnedChar: failed to resolve required signatures (ItemRender=%d, NodeRender=%d, NodeDtor=%d, NodeAnimEval=%d, CharTexTable=0x%08X).",
            itemRenderAddr.has_value() ? 1 : 0,
            nodeRenderAddr.has_value() ? 1 : 0,
            nodeDtorAddr.has_value() ? 1 : 0,
            nodeAnimEvalAddr.has_value() ? 1 : 0,
            static_cast<unsigned>(resolvedTexTable)
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    ClearSkinnedCharSocketCache();
    g_lastObservedSceneMode.store(
        static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown), std::memory_order_release);
    g_charTexTableAddr.store(resolvedTexTable, std::memory_order_release);

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("SkinnedChar: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("SkinnedChar: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            MH_RemoveHook(target);
            targetSlot = nullptr;
            origAtomic.store(nullptr, std::memory_order_release);
            return false;
        }
        return true;
    };

    if (!installOne(*itemRenderAddr, reinterpret_cast<void*>(&HookedY2kItemRender), g_y2kItemRenderTarget, g_origY2kItemRender, "CY2KItem::Render") ||
        !installOne(*nodeRenderAddr, reinterpret_cast<void*>(&HookedC3dNodeRender), g_c3dNodeRenderTarget, g_origC3dNodeRender, "C3DNode::Render") ||
        !installOne(*nodeDtorAddr, reinterpret_cast<void*>(&HookedC3dNodeDtor), g_c3dNodeDtorTarget, g_origC3dNodeDtor, "C3DNode::dtor") ||
        !installOne(*nodeAnimEvalAddr, reinterpret_cast<void*>(&HookedC3dNodeAnimEvaluate), g_c3dNodeAnimEvalTarget, g_origC3dNodeAnimEval, "C3DNodeAnim::Evaluate")) {
        UninstallSkinnedCharPatch();
        return false;
    }

    InstallMissionTracker();
    RegisterMissionLifecycleCallback(&OnMissionLifecycleChangedSkinnedChar);
    RegisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndSkinnedChar);

    BW_LOG_INFO(
        "SkinnedChar: hooks installed (ItemRender=0x%08X, NodeRender=0x%08X, NodeDtor=0x%08X, NodeAnimEval=0x%08X, CharTexTable=0x%08X).",
        static_cast<unsigned>(*itemRenderAddr),
        static_cast<unsigned>(*nodeRenderAddr),
        static_cast<unsigned>(*nodeDtorAddr),
        static_cast<unsigned>(*nodeAnimEvalAddr),
        static_cast<unsigned>(resolvedTexTable)
    );
    return true;
}

void UninstallSkinnedCharPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    UnregisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndSkinnedChar);
    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChangedSkinnedChar);

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_c3dNodeAnimEvalTarget, g_origC3dNodeAnimEval);
    removeOne(g_c3dNodeDtorTarget, g_origC3dNodeDtor);
    removeOne(g_c3dNodeRenderTarget, g_origC3dNodeRender);
    removeOne(g_y2kItemRenderTarget, g_origY2kItemRender);

    g_charTexTableAddr.store(0u, std::memory_order_release);
    g_lastObservedSceneMode.store(
        static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown), std::memory_order_release);
    ClearSkinnedCharSocketCache();
}

} // namespace bw
