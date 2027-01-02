#include "hook/patch_blast_cutout.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_runtime.h"
#include "hook/patch_active_pause.h"
#include "hook/patch_grass_bridge.h"
#include "hook/patch_render_pass.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace bw {

namespace {

using FxTickFn = void(__thiscall*)(void* self, uint32_t dt);
using SaveMissionFn = HRESULT(__thiscall*)(void* mission, Msvc6StringByVal filePath);
using LoadMissionFn = HRESULT(__thiscall*)(void* mission, Msvc6StringByVal filePath, uint32_t isSavegame);
using TransformPointVfuncFn = void(__thiscall*)(void* node, float* pt);

constexpr int kMaxHierarchyDepth = 64;
constexpr size_t kMaxPendingBlastStamps = 1024u;
constexpr uint64_t kIniHotReloadIntervalMs = 500u;

std::atomic<bool> g_installed{false};
std::atomic<bool> g_grassBlastCutout{true};
std::atomic<float> g_grassBlastRadiusScale{1.0f};
std::atomic<bool> g_blastPersistence{true};
std::atomic<bool> g_blastDebugLog{false};

std::wstring g_exeDir;
std::wstring g_iniPath;
std::mutex g_reloadMutex;
uint64_t g_lastIniCheckTickMs = 0u;
uint64_t g_lastIniWriteTime = 0u;

void* g_fxEx01TickTarget = nullptr;
void* g_fxExpPart01TickTarget = nullptr;
void* g_fxShellHitTickTarget = nullptr;
void* g_fxFireShape01TickTarget = nullptr;
void* g_fxFire01TickTarget = nullptr;
void* g_missionSaveTarget = nullptr;
void* g_missionLoadTarget = nullptr;

std::atomic<FxTickFn> g_origFxEx01Tick{nullptr};
std::atomic<FxTickFn> g_origFxExpPart01Tick{nullptr};
std::atomic<FxTickFn> g_origFxShellHitTick{nullptr};
std::atomic<FxTickFn> g_origFxFireShape01Tick{nullptr};
std::atomic<FxTickFn> g_origFxFire01Tick{nullptr};
std::atomic<SaveMissionFn> g_origMissionSave{nullptr};
std::atomic<LoadMissionFn> g_origMissionLoad{nullptr};

BlastFxTracker g_fxTracker;
BlastLifecycleCoordinator g_lifecycle;

std::mutex g_pendingMutex;
std::vector<BwDx7BlastStamp> g_pendingStamps;

std::atomic<const void*> g_lastLandscapePtr{nullptr};
std::atomic<uint32_t> g_lastMapWidth{0u};
std::atomic<uint32_t> g_lastMapHeight{0u};

struct MissionSaveLoadObserverEntry {
    MissionSaveObserverFn onSave = nullptr;
    MissionLoadObserverFn onLoad = nullptr;
};
std::mutex g_saveLoadObserversMutex;
std::vector<MissionSaveLoadObserverEntry> g_saveLoadObservers;

void NotifyMissionSaveObservers(const std::string& savePath, const std::wstring& exeDir) {
    std::vector<MissionSaveLoadObserverEntry> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_saveLoadObserversMutex);
        snapshot = g_saveLoadObservers;
    }
    for (const auto& entry : snapshot) {
        if (entry.onSave) {
            entry.onSave(savePath, exeDir);
        }
    }
}

void NotifyMissionLoadObservers(const std::string& loadPath, bool isSavegame, const std::wstring& exeDir) {
    std::vector<MissionSaveLoadObserverEntry> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_saveLoadObserversMutex);
        snapshot = g_saveLoadObservers;
    }
    for (const auto& entry : snapshot) {
        if (entry.onLoad) {
            entry.onLoad(loadPath, isSavegame, exeDir);
        }
    }
}

bool IsFinite3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool SafeCopyBytesSeh(const void* src, void* dst, size_t count) noexcept {
    if (!src || !dst || count == 0u) {
        return false;
    }
    __try {
        std::memcpy(dst, src, count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadFxTimingSeh(
    const void* fxPtr,
    uint32_t& outCurTime,
    uint32_t& outStartTime,
    uint32_t& outEndTime
) noexcept {
    if (!fxPtr) {
        return false;
    }
    __try {
        const auto* bytes = static_cast<const uint8_t*>(fxPtr);
        std::memcpy(&outCurTime, bytes + kBlastFxCurTimeOffset, sizeof(outCurTime));
        std::memcpy(&outStartTime, bytes + kBlastFxStartTimeOffset, sizeof(outStartTime));
        std::memcpy(&outEndTime, bytes + kBlastFxEndTimeOffset, sizeof(outEndTime));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadFxVec3Seh(const void* fxPtr, size_t offset, float outPos[3]) noexcept {
    if (!fxPtr || !outPos) {
        return false;
    }
    __try {
        const auto* bytes = static_cast<const uint8_t*>(fxPtr);
        std::memcpy(outPos, bytes + offset, sizeof(float) * 3u);
        return IsFinite3(outPos);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadFxFloatSeh(const void* fxPtr, size_t offset, float& outValue) noexcept {
    if (!fxPtr) {
        return false;
    }
    __try {
        const auto* bytes = static_cast<const uint8_t*>(fxPtr);
        std::memcpy(&outValue, bytes + offset, sizeof(outValue));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeTransformPointHierarchySeh(const void* startNode, float pt[3]) noexcept {
    if (!startNode || !pt) {
        return false;
    }
    __try {
        const void* cur = startNode;
        for (int depth = 0; cur != nullptr && depth < kMaxHierarchyDepth; ++depth) {
            const auto* const* vtable = *reinterpret_cast<const void* const* const*>(cur);
            if (!vtable) {
                return false;
            }
            const void* fnPtr = vtable[kBlastFxNodeTransformVfuncSlot];
            if (!fnPtr) {
                return false;
            }
            auto fn = reinterpret_cast<TransformPointVfuncFn>(const_cast<void*>(fnPtr));
            fn(const_cast<void*>(cur), pt);
            cur = *reinterpret_cast<const void* const*>(
                static_cast<const uint8_t*>(cur) + kBlastFxNodeParentOffset
            );
        }
        return IsFinite3(pt);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadLandscapeBoundsSeh(const void* landscape, uint32_t& outW, uint32_t& outH) noexcept {
    if (!landscape) {
        return false;
    }
    __try {
        const auto* bytes = static_cast<const uint8_t*>(landscape);
        std::memcpy(&outW, bytes + kBlastLandscapeWorldWidthOffset, sizeof(outW));
        std::memcpy(&outH, bytes + kBlastLandscapeWorldHeightOffset, sizeof(outH));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

float SafeSampleTerrainHeightSeh(
    const void* landscape,
    float x,
    float y,
    float fallbackZ
) noexcept {
    __try {
        return SamplePauseTerrainHeight(landscape, x, y, fallbackZ);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return fallbackZ;
    }
}

std::string WidePathToUtf8(const std::wstring& wide) noexcept {
    if (wide.empty() || wide.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
        return {};
    }
    try {
        const int required = WideCharToMultiByte(
            CP_UTF8,
            0,
            wide.data(),
            static_cast<int>(wide.size()),
            nullptr,
            0,
            nullptr,
            nullptr
        );
        if (required <= 0) {
            return {};
        }
        std::string out(static_cast<size_t>(required), '\0');
        const int written = WideCharToMultiByte(
            CP_UTF8,
            0,
            wide.data(),
            static_cast<int>(wide.size()),
            out.data(),
            required,
            nullptr,
            nullptr
        );
        if (written <= 0) {
            return {};
        }
        out.resize(static_cast<size_t>(written));
        return out;
    } catch (...) {
        return {};
    }
}

std::wstring QueryExecutableDirectoryW() {
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0u || len >= MAX_PATH) {
        return L".";
    }
    std::wstring s(path, len);
    const size_t slash = s.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? s.substr(0, slash) : L".";
}

uint64_t QueryFileWriteTimeU64(const std::wstring& path) noexcept {
    if (path.empty()) {
        return 0u;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return 0u;
    }
    return (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32u) |
           static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
}

void ApplyTerrainConfigAtomics(const TerrainConfig& t) noexcept {
    g_grassBlastCutout.store(t.grassBlastCutout, std::memory_order_release);
    const float clampedScale = std::isfinite(t.grassBlastRadiusScale)
        ? std::clamp(t.grassBlastRadiusScale, kBlastRadiusScaleMin, kBlastRadiusScaleMax)
        : 1.0f;
    g_grassBlastRadiusScale.store(clampedScale, std::memory_order_release);
    g_blastPersistence.store(t.blastPersistence, std::memory_order_release);
    g_blastDebugLog.store(t.blastDebugLog, std::memory_order_release);
}

void MaybeReloadBlastTerrainConfig() noexcept {
    if (g_iniPath.empty()) {
        return;
    }
    const uint64_t nowMs = GetTickCount64();
    std::unique_lock<std::mutex> lock(g_reloadMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        return;
    }
    if (g_lastIniCheckTickMs != 0u && (nowMs - g_lastIniCheckTickMs) < kIniHotReloadIntervalMs) {
        return;
    }
    g_lastIniCheckTickMs = nowMs;

    const uint64_t mtime = QueryFileWriteTimeU64(g_iniPath);
    if (mtime == 0u || mtime == g_lastIniWriteTime) {
        return;
    }
    g_lastIniWriteTime = mtime;

    try {
        std::ifstream ifs(g_iniPath.c_str(), std::ios::binary);
        if (!ifs) {
            return;
        }
        std::ostringstream oss;
        oss << ifs.rdbuf();
        const Config parsed = ParseConfigText(oss.str());
        ApplyTerrainConfigAtomics(parsed.terrain);
    } catch (...) {
    }
}

uint32_t MakeBlastStampSeed(
    BlastFxKind kind,
    const void* fxPtr,
    uint32_t startTime,
    uint32_t curTime,
    float x,
    float y
) noexcept {
    uint32_t h = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fxPtr));
    h ^= startTime * 0x9E3779B1u;
    h ^= curTime * 0x85EBCA6Bu;
    h ^= static_cast<uint32_t>(kind) * 0xC2B2AE35u;
    const float clampedX = std::clamp(x, -65536.0f, 65536.0f);
    const float clampedY = std::clamp(y, -65536.0f, 65536.0f);
    const int32_t qx = static_cast<int32_t>(std::floor(clampedX * 4.0f));
    const int32_t qy = static_cast<int32_t>(std::floor(clampedY * 4.0f));
    h ^= static_cast<uint32_t>(qx) * 374761393u;
    h ^= static_cast<uint32_t>(qy) * 668265263u;
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    h *= 0x846CA68Bu;
    h ^= h >> 16u;
    return (h != 0u) ? h : 1u;
}

bool IsBlastHarvestActiveScene() noexcept {
    // Note: RenderPassBridgeClient::CurrentSceneMode() is scoped around ::Render calls
    // (returning Unknown during ::Tick), while GetActiveMission() is non-null across the
    // entire mission simulation lifecycle (excluding Bunker and Start menu).
    const dx7_bridge::SceneMode mode = GetRenderPassBridgeClient().CurrentSceneMode();
    if (mode == dx7_bridge::SceneMode::Bunker || mode == dx7_bridge::SceneMode::Start) {
        return false;
    }
    return (mode == dx7_bridge::SceneMode::Mission) || (GetActiveMission() != nullptr);
}

void EnqueuePendingStamp(const BwDx7BlastStamp& stamp) noexcept {
    try {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        if (g_pendingStamps.size() >= kMaxPendingBlastStamps) {
            return;
        }
        g_pendingStamps.push_back(stamp);
    } catch (...) {
    }
}

void ClearPendingStamps() noexcept {
    std::lock_guard<std::mutex> lock(g_pendingMutex);
    g_pendingStamps.clear();
}

void ResetObservedLandscapeCache() noexcept {
    g_lastLandscapePtr.store(nullptr, std::memory_order_release);
    g_lastMapWidth.store(0u, std::memory_order_release);
    g_lastMapHeight.store(0u, std::memory_order_release);
}

void FlushPendingBlastStamps() noexcept {
    std::vector<BwDx7BlastStamp> local;
    {
        std::lock_guard<std::mutex> lock(g_pendingMutex);
        if (g_pendingStamps.empty()) {
            return;
        }
        local.swap(g_pendingStamps);
    }

    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();
    const size_t total = local.size();
    size_t offset = 0u;
    while (offset < total) {
        const uint32_t chunk = static_cast<uint32_t>(
            std::min<size_t>(total - offset, dx7_bridge::kMaxSubmittedBlastStampsPerCall)
        );
        bridge.SubmitBlastStamps(local.data() + offset, chunk);
        offset += chunk;
    }
}

void ClearRuntimeBlastState() noexcept {
    g_fxTracker.Reset();
    ClearPendingStamps();
    ResetObservedLandscapeCache();
    GetRenderPassBridgeClient().ClearBlastMask();
}

void HarvestBlastFromFxTick(BlastFxKind kind, void* self, uint32_t dt) noexcept {
    if (!self || !g_installed.load(std::memory_order_acquire)) {
        return;
    }
    if (dt == 0u || IsActivePauseEngaged()) {
        return;
    }
    if (!g_grassBlastCutout.load(std::memory_order_acquire)) {
        return;
    }
    if (!IsBlastHarvestActiveScene()) {
        return;
    }

    uint32_t curTime = 0u;
    uint32_t startTime = 0u;
    uint32_t endTime = 0u;
    if (!SafeReadFxTimingSeh(self, curTime, startTime, endTime)) {
        return;
    }

    // Remove expired FX instances immediately before GlobalEffects::Tick frees them back
    // to MSVC6's LIFO small-block heap (where new explosions reuse the same pointer with startTime == 0).
    if (endTime != 0u && curTime > endTime) {
        g_fxTracker.Remove(self);
        return;
    }
    const bool active = (kind == BlastFxKind::Fire01)
        ? (curTime > startTime && (endTime == 0u || curTime <= endTime))
        : (curTime > startTime && curTime <= endTime);
    if (!active) {
        return;
    }

    float worldPos[3] = {0.0f, 0.0f, 0.0f};
    bool hasPos = false;
    if (kind == BlastFxKind::ExpPart01 ||
        kind == BlastFxKind::ShellHit ||
        kind == BlastFxKind::Fire01) {
        hasPos = SafeReadFxVec3Seh(self, kBlastFxWorldPosOffset, worldPos);
    }
    if (!hasPos) {
        worldPos[0] = 0.0f;
        worldPos[1] = 0.0f;
        worldPos[2] = 0.0f;
        hasPos = SafeTransformPointHierarchySeh(self, worldPos);
    }
    if (!hasPos) {
        return;
    }

    const size_t sizeOffset = (kind == BlastFxKind::Ex01 || kind == BlastFxKind::FireShape01)
        ? kBlastFxSizeOffsetShape
        : kBlastFxSizeOffsetParticle;
    float rawEffectSize = 0.0f;
    if (!SafeReadFxFloatSeh(self, sizeOffset, rawEffectSize)) {
        rawEffectSize = 0.0f;
    }

    const float groundZ = SafeSampleTerrainHeightSeh(
        GetObservedLandscapeWorld(), worldPos[0], worldPos[1], worldPos[2]);
    const float radiusScale = g_grassBlastRadiusScale.load(std::memory_order_acquire);
    const uint32_t seed = MakeBlastStampSeed(kind, self, startTime, curTime, worldPos[0], worldPos[1]);

    BwDx7BlastStamp stamp{};
    if (!ComputeBlastStamp(
            kind,
            worldPos[0], worldPos[1], worldPos[2],
            groundZ,
            rawEffectSize,
            radiusScale,
            seed,
            stamp)) {
        return;
    }

    if (!g_fxTracker.ShouldStamp(kind, self, startTime, curTime, worldPos[0], worldPos[1])) {
        return;
    }

    EnqueuePendingStamp(stamp);

    if (g_blastDebugLog.load(std::memory_order_acquire)) {
        BW_LOG_INFO(
            "BlastCutout: %s pos=(%.2f, %.2f, %.2f) groundZ=%.2f size=%.2f -> r=%.2f str=%.2f flags=%u",
            BlastFxKindName(kind),
            worldPos[0], worldPos[1], worldPos[2],
            groundZ,
            rawEffectSize,
            stamp.radius,
            stamp.strength,
            static_cast<unsigned>(stamp.flags)
        );
    }
}

void __fastcall HookedFxEx01Tick(void* self, void* /*edx*/, uint32_t dt) {
    FxTickFn orig = g_origFxEx01Tick.load(std::memory_order_acquire);
    if (orig) {
        orig(self, dt);
    }
    HarvestBlastFromFxTick(BlastFxKind::Ex01, self, dt);
}

void __fastcall HookedFxExpPart01Tick(void* self, void* /*edx*/, uint32_t dt) {
    FxTickFn orig = g_origFxExpPart01Tick.load(std::memory_order_acquire);
    if (orig) {
        orig(self, dt);
    }
    HarvestBlastFromFxTick(BlastFxKind::ExpPart01, self, dt);
}

void __fastcall HookedFxShellHitTick(void* self, void* /*edx*/, uint32_t dt) {
    FxTickFn orig = g_origFxShellHitTick.load(std::memory_order_acquire);
    if (orig) {
        orig(self, dt);
    }
    HarvestBlastFromFxTick(BlastFxKind::ShellHit, self, dt);
}

void __fastcall HookedFxFireShape01Tick(void* self, void* /*edx*/, uint32_t dt) {
    FxTickFn orig = g_origFxFireShape01Tick.load(std::memory_order_acquire);
    if (orig) {
        orig(self, dt);
    }
    HarvestBlastFromFxTick(BlastFxKind::FireShape01, self, dt);
}

void __fastcall HookedFxFire01Tick(void* self, void* /*edx*/, uint32_t dt) {
    FxTickFn orig = g_origFxFire01Tick.load(std::memory_order_acquire);
    if (orig) {
        orig(self, dt);
    }
    HarvestBlastFromFxTick(BlastFxKind::Fire01, self, dt);
}

HRESULT __fastcall HookedMissionSave(
    void* mission,
    void* /*edx*/,
    Msvc6StringByVal filePath
) {
    std::string savePath;
    const bool hasPath = ExtractMsvc6StringSafe(filePath, savePath);

    SaveMissionFn orig = g_origMissionSave.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    // Pass raw 16-byte POD verbatim so retail SaveMission destroys its MSVC6 string once (ret 0x10).
    const HRESULT hr = orig(mission, filePath);

    if (SUCCEEDED(hr) && g_installed.load(std::memory_order_acquire)) {
        MaybeReloadBlastTerrainConfig();
        if (g_blastPersistence.load(std::memory_order_acquire) && hasPath && !savePath.empty()) {
            NotifyBlastCutoutLandscapeObserved(GetObservedLandscapeWorld());
            FlushPendingBlastStamps();
            const std::wstring sidecarPath = ResolveSidecarPathW(savePath, g_exeDir);
            if (!sidecarPath.empty()) {
                const bool ok = GetRenderPassBridgeClient().SaveBlastMask(sidecarPath.c_str());
                if (g_blastDebugLog.load(std::memory_order_acquire)) {
                    const std::string sidecarUtf8 = WidePathToUtf8(sidecarPath);
                    BW_LOG_INFO("BlastCutout: SaveBlastMask(%s) -> %d", sidecarUtf8.c_str(), ok ? 1 : 0);
                } else if (!ok) {
                    const std::string sidecarUtf8 = WidePathToUtf8(sidecarPath);
                    BW_LOG_WARN("BlastCutout: SaveBlastMask failed for '%s'.", sidecarUtf8.c_str());
                }
            }
        }
        if (hasPath && !savePath.empty()) {
            NotifyMissionSaveObservers(savePath, g_exeDir);
        }
    }

    return hr;
}

HRESULT __fastcall HookedMissionLoad(
    void* mission,
    void* /*edx*/,
    Msvc6StringByVal filePath,
    uint32_t isSavegame
) {
    std::string loadPath;
    const bool hasPath = ExtractMsvc6StringSafe(filePath, loadPath);

    if (g_installed.load(std::memory_order_acquire)) {
        MaybeReloadBlastTerrainConfig();
        g_fxTracker.Reset();
        ClearPendingStamps();
        ResetObservedLandscapeCache();
        g_lifecycle.BeginLoad(isSavegame != 0u);
        GetRenderPassBridgeClient().ClearBlastMask();
        GetRenderPassBridgeClient().ClearAssetCaches();
    }

    LoadMissionFn orig = g_origMissionLoad.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    // Pass raw 16-byte POD verbatim so retail LoadMission destroys its MSVC6 string once (ret 0x14).
    const HRESULT hr = orig(mission, filePath, isSavegame);

    if (g_installed.load(std::memory_order_acquire)) {
        bool sidecarLoaded = false;
        if (SUCCEEDED(hr) &&
            isSavegame != 0u &&
            g_blastPersistence.load(std::memory_order_acquire) &&
            hasPath &&
            !loadPath.empty()) {
            const std::wstring sidecarPath = ResolveSidecarPathW(loadPath, g_exeDir);
            if (!sidecarPath.empty()) {
                sidecarLoaded = GetRenderPassBridgeClient().LoadBlastMask(sidecarPath.c_str());
                if (g_blastDebugLog.load(std::memory_order_acquire)) {
                    const std::string sidecarUtf8 = WidePathToUtf8(sidecarPath);
                    BW_LOG_INFO("BlastCutout: LoadBlastMask(%s) -> %d", sidecarUtf8.c_str(), sidecarLoaded ? 1 : 0);
                }
            }
        }
        g_lifecycle.EndLoad(mission, SUCCEEDED(hr), sidecarLoaded);
        if (SUCCEEDED(hr) && hasPath && !loadPath.empty()) {
            NotifyMissionLoadObservers(loadPath, isSavegame != 0u, g_exeDir);
        }
    }

    return hr;
}

void OnPreWorldGeometryEndBlast(dx7_bridge::SceneMode mode) noexcept {
    if (!g_installed.load(std::memory_order_acquire)) {
        return;
    }
    if (mode != dx7_bridge::SceneMode::Mission) {
        return;
    }
    MaybeReloadBlastTerrainConfig();
    FlushPendingBlastStamps();
}

void OnMissionLifecycleChangedBlast(void* previousMission, void* currentMission) {
    if (!g_installed.load(std::memory_order_acquire)) {
        return;
    }
    if (g_lifecycle.ShouldClearOnMissionLifecycle(previousMission, currentMission)) {
        ClearRuntimeBlastState();
    }
}

bool HasDotDotTraversalComponent(const std::wstring& path) noexcept {
    size_t pos = 0u;
    while (pos <= path.size()) {
        const size_t sep = path.find_first_of(L"\\/", pos);
        const size_t end = (sep == std::wstring::npos) ? path.size() : sep;
        const size_t segLen = end - pos;
        if (segLen == 2u && path[pos] == L'.' && path[pos + 1u] == L'.') {
            return true;
        }
        if (sep == std::wstring::npos) {
            break;
        }
        pos = sep + 1u;
    }
    return false;
}

} // namespace

bool ExtractMsvc6StringSafe(const Msvc6StringByVal& s, std::string& out) noexcept {
    out.clear();
    if (!s.ptr || s.len == 0u || s.len > kMsvc6StringMaxLen) {
        return false;
    }

    char stackBuf[kMsvc6StringMaxLen]{};
    if (!SafeCopyBytesSeh(s.ptr, stackBuf, static_cast<size_t>(s.len))) {
        return false;
    }

    try {
        out.assign(stackBuf, static_cast<size_t>(s.len));
        return true;
    } catch (...) {
        out.clear();
        return false;
    }
}

std::wstring ResolveSidecarPathW(std::string_view retailSavePath, const std::wstring& baseDir) {
    if (retailSavePath.empty() || retailSavePath.size() > kMsvc6StringMaxLen) {
        return {};
    }
    if (retailSavePath.find('\0') != std::string_view::npos) {
        return {};
    }

    const int wideLen = MultiByteToWideChar(
        CP_ACP,
        0,
        retailSavePath.data(),
        static_cast<int>(retailSavePath.size()),
        nullptr,
        0
    );
    if (wideLen <= 0) {
        return {};
    }

    std::wstring wpath(static_cast<size_t>(wideLen), L'\0');
    const int converted = MultiByteToWideChar(
        CP_ACP,
        0,
        retailSavePath.data(),
        static_cast<int>(retailSavePath.size()),
        wpath.data(),
        wideLen
    );
    if (converted != wideLen) {
        return {};
    }

    // Trim leading/trailing ASCII whitespace.
    auto isSpace = [](wchar_t c) noexcept {
        return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
    };
    while (!wpath.empty() && isSpace(wpath.front())) {
        wpath.erase(wpath.begin());
    }
    while (!wpath.empty() && isSpace(wpath.back())) {
        wpath.pop_back();
    }
    if (wpath.empty()) {
        return {};
    }

    // Reject trailing directory separators (must name a file).
    if (wpath.back() == L'\\' || wpath.back() == L'/') {
        return {};
    }

    // Reject any ".." traversal component.
    if (HasDotDotTraversalComponent(wpath)) {
        return {};
    }

    // Normalize '/' to '\\' for canonical Win32 path handling.
    for (wchar_t& ch : wpath) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }

    const bool isDriveAbsolute =
        wpath.size() >= 3u &&
        std::iswalpha(static_cast<wint_t>(wpath[0])) != 0 &&
        wpath[1] == L':' &&
        wpath[2] == L'\\';
    const bool isUncAbsolute =
        wpath.size() >= 2u &&
        wpath[0] == L'\\' &&
        wpath[1] == L'\\';
    const bool isAbsolute = isDriveAbsolute || isUncAbsolute;

    // Reject ambiguous drive-relative ("C:foo.sav") or unexpected colons (ADS).
    const size_t colonStart = isDriveAbsolute ? 2u : 0u;
    if (wpath.find(L':', colonStart) != std::wstring::npos) {
        return {};
    }
    // Reject single-backslash root-relative paths ("\foo.sav").
    if (!isAbsolute && wpath.front() == L'\\') {
        return {};
    }

    std::wstring resolved;
    if (isAbsolute) {
        resolved = std::move(wpath);
    } else {
        // Strip redundant leading ".\\" prefixes before joining with baseDir.
        while (wpath.size() >= 2u && wpath[0] == L'.' && wpath[1] == L'\\') {
            wpath.erase(0u, 2u);
        }
        if (wpath.empty() || wpath == L"." || wpath.back() == L'\\') {
            return {};
        }

        if (baseDir.empty()) {
            resolved = std::move(wpath);
        } else {
            resolved = baseDir;
            for (wchar_t& ch : resolved) {
                if (ch == L'/') {
                    ch = L'\\';
                }
            }
            if (!resolved.empty() && resolved.back() != L'\\') {
                resolved.push_back(L'\\');
            }
            resolved += wpath;
        }
    }

    // Reject bare "." filename after stripping.
    if (resolved.empty() || resolved.back() == L'\\' ||
        (resolved.size() >= 2u && resolved[resolved.size() - 2u] == L'\\' && resolved.back() == L'.')) {
        return {};
    }

    resolved += L".bwscorch";
    return resolved;
}

const char* BlastFxKindName(BlastFxKind kind) noexcept {
    switch (kind) {
        case BlastFxKind::Ex01:        return "Ex01";
        case BlastFxKind::ExpPart01:   return "ExpPart01";
        case BlastFxKind::ShellHit:    return "ShellHit";
        case BlastFxKind::FireShape01: return "FireShape01";
        case BlastFxKind::Fire01:      return "Fire01";
        default:                       return "Unknown";
    }
}

bool IsBlastFireKind(BlastFxKind kind) noexcept {
    return kind == BlastFxKind::FireShape01 || kind == BlastFxKind::Fire01;
}

bool ComputeBlastStamp(
    BlastFxKind kind,
    float x,
    float y,
    float z,
    float groundZ,
    float rawEffectSize,
    float radiusScale,
    uint32_t seed,
    BwDx7BlastStamp& outStamp
) noexcept {
    std::memset(&outStamp, 0, sizeof(outStamp));
    if (!std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(z) || !std::isfinite(groundZ)) {
        return false;
    }

    const bool hasValidSize = std::isfinite(rawEffectSize) && rawEffectSize > 0.0f;
    float baseRadius = 0.0f;
    float strength = 0.0f;
    uint32_t flags = 0u;

    switch (kind) {
        case BlastFxKind::Ex01: {
            const float size = hasValidSize ? rawEffectSize : 1.5f;
            baseRadius = std::clamp(1.35f + size * 1.15f, 1.5f, 8.5f);
            strength = 1.00f;
            flags = 0u;
            break;
        }
        case BlastFxKind::ExpPart01: {
            const float size = hasValidSize ? rawEffectSize : 1.5f;
            baseRadius = std::clamp(1.20f + size * 0.95f, 1.2f, 7.5f);
            strength = 0.95f;
            flags = 0u;
            break;
        }
        case BlastFxKind::ShellHit: {
            const float size = hasValidSize ? rawEffectSize : 1.0f;
            baseRadius = std::clamp(0.95f + size * 0.85f, 0.9f, 5.5f);
            strength = 0.90f;
            flags = 0u;
            break;
        }
        case BlastFxKind::FireShape01: {
            const float size = hasValidSize ? rawEffectSize : 1.0f;
            baseRadius = std::clamp(0.90f + size * 0.90f, 0.9f, 4.5f);
            strength = 0.85f;
            flags = dx7_bridge::kBlastStampFlagFire;
            break;
        }
        case BlastFxKind::Fire01: {
            const float size = hasValidSize ? rawEffectSize : 1.0f;
            baseRadius = std::clamp(0.85f + size * 0.75f, 0.8f, 4.0f);
            strength = 0.80f;
            flags = dx7_bridge::kBlastStampFlagFire;
            break;
        }
        default:
            return false;
    }

    const float safeScale = std::isfinite(radiusScale)
        ? std::clamp(radiusScale, kBlastRadiusScaleMin, kBlastRadiusScaleMax)
        : 1.0f;
    baseRadius *= safeScale;

    const float heightAbove = std::max(0.0f, z - groundZ);
    const float atten = std::max(0.0f, 1.0f - heightAbove / (baseRadius * kBlastAerialHeightFactor));
    const float finalRadius = baseRadius * atten;
    const float finalStrength = strength * atten;

    if (!std::isfinite(finalRadius) || !std::isfinite(finalStrength) ||
        finalRadius < kBlastMinFinalRadius || finalStrength < kBlastMinFinalStrength) {
        return false;
    }

    outStamp.pos[0] = x;
    outStamp.pos[1] = y;
    outStamp.radius = finalRadius;
    outStamp.strength = std::clamp(finalStrength, 0.0f, 1.0f);
    outStamp.seed = seed;
    outStamp.flags = flags;
    return true;
}

bool BlastFxTracker::ShouldStamp(
    BlastFxKind kind,
    const void* fxPtr,
    uint32_t startTime,
    uint32_t curTime,
    float x,
    float y
) noexcept {
    if (!fxPtr || !std::isfinite(x) || !std::isfinite(y)) {
        return false;
    }

    const bool isFire = IsBlastFireKind(kind);

    try {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(fxPtr);
        if (it != entries_.end()) {
            TrackedEntry& entry = it->second;
            // Detect non-wraparound curTime rewind (e.g. recycled heap pointer or restarted FX
            // with 0-based local curTime resetting from 48 -> 16) while preserving genuine
            // uint32_t wraparound forward steps (e.g. 0xFFFFFFF0 -> 0x00000010, delta = 32).
            const uint32_t tickDelta = static_cast<uint32_t>(curTime - entry.lastSeenCurTime);
            const bool curTimeRewound =
                (curTime != entry.lastSeenCurTime) && (tickDelta >= 0x80000000u);

            if (entry.startTime != startTime || entry.isFire != isFire || curTimeRewound) {
                entry.startTime = startTime;
                entry.lastStampMs = curTime;
                entry.lastSeenCurTime = curTime;
                entry.lastX = x;
                entry.lastY = y;
                entry.isFire = isFire;
                return true;
            }

            entry.lastSeenCurTime = curTime;
            if (!isFire) {
                return false;
            }

            // Fire re-stamp: requires both >= 0.75m movement and >= 250ms elapsed (wrap-safe).
            const float dx = x - entry.lastX;
            const float dy = y - entry.lastY;
            const float distSq = dx * dx + dy * dy;
            const uint32_t elapsedMs = static_cast<uint32_t>(curTime - entry.lastStampMs);
            if (distSq >= (kBlastFireRestampMinDist * kBlastFireRestampMinDist) &&
                elapsedMs >= kBlastFireRestampMinIntervalMs) {
                entry.lastStampMs = curTime;
                entry.lastX = x;
                entry.lastY = y;
                return true;
            }
            return false;
        }

        while (entries_.size() >= kBlastFxTrackerMaxEntries && !order_.empty()) {
            const void* oldest = order_.front();
            order_.pop_front();
            entries_.erase(oldest);
        }

        order_.push_back(fxPtr);
        TrackedEntry fresh{};
        fresh.startTime = startTime;
        fresh.lastStampMs = curTime;
        fresh.lastSeenCurTime = curTime;
        fresh.lastX = x;
        fresh.lastY = y;
        fresh.isFire = isFire;
        fresh.orderIt = std::prev(order_.end());
        entries_.emplace(fxPtr, fresh);
        return true;
    } catch (...) {
        return false;
    }
}

void BlastFxTracker::Remove(const void* fxPtr) noexcept {
    if (!fxPtr) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(fxPtr);
    if (it != entries_.end()) {
        order_.erase(it->second.orderIt);
        entries_.erase(it);
    }
}

void BlastFxTracker::Reset() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    order_.clear();
}

size_t BlastFxTracker::Size() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

void BlastLifecycleCoordinator::BeginLoad(bool isSavegame) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    loadingSavegame_ = isSavegame;
    skipNextMissionStartClear_ = false;
    skipNextMissionEnterClear_ = false;
    loadedMission_ = nullptr;
}

void BlastLifecycleCoordinator::EndLoad(
    void* mission,
    bool loadSucceeded,
    bool sidecarLoaded
) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (loadSucceeded && loadingSavegame_ && sidecarLoaded) {
        skipNextMissionStartClear_ = true;
        skipNextMissionEnterClear_ = true;
        loadedMission_ = mission;
    } else {
        skipNextMissionStartClear_ = false;
        skipNextMissionEnterClear_ = false;
        loadedMission_ = nullptr;
    }
    loadingSavegame_ = false;
}

bool BlastLifecycleCoordinator::ShouldClearOnMissionStartFinal(void* mission) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (skipNextMissionStartClear_ &&
        (loadedMission_ == nullptr || mission == nullptr || loadedMission_ == mission)) {
        skipNextMissionStartClear_ = false;
        return false;
    }
    skipNextMissionStartClear_ = false;
    skipNextMissionEnterClear_ = false;
    loadedMission_ = nullptr;
    return true;
}

bool BlastLifecycleCoordinator::ShouldClearOnMissionLifecycle(
    void* previousMission,
    void* currentMission
) noexcept {
    if (previousMission == currentMission) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (currentMission == nullptr) {
        // Mission exit always clears the mask and disarms any pending preserve flags.
        skipNextMissionStartClear_ = false;
        skipNextMissionEnterClear_ = false;
        loadedMission_ = nullptr;
        return true;
    }

    if (skipNextMissionEnterClear_ &&
        (loadedMission_ == nullptr || loadedMission_ == currentMission)) {
        skipNextMissionEnterClear_ = false;
        return false;
    }

    skipNextMissionStartClear_ = false;
    skipNextMissionEnterClear_ = false;
    loadedMission_ = nullptr;
    return true;
}

bool BlastLifecycleCoordinator::IsSkipNextMissionStartClearArmed() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return skipNextMissionStartClear_;
}

void BlastLifecycleCoordinator::Reset() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    loadingSavegame_ = false;
    skipNextMissionStartClear_ = false;
    skipNextMissionEnterClear_ = false;
    loadedMission_ = nullptr;
}

void NotifyBlastCutoutLandscapeObserved(const void* landscape) noexcept {
    if (!landscape || !g_installed.load(std::memory_order_acquire)) {
        return;
    }

    uint32_t w = 0u;
    uint32_t h = 0u;
    if (!SafeReadLandscapeBoundsSeh(landscape, w, h)) {
        return;
    }
    if (w < kBlastMinMapBound || w > kBlastMaxMapBound ||
        h < kBlastMinMapBound || h > kBlastMaxMapBound) {
        return;
    }

    if (g_lastLandscapePtr.load(std::memory_order_acquire) == landscape &&
        g_lastMapWidth.load(std::memory_order_acquire) == w &&
        g_lastMapHeight.load(std::memory_order_acquire) == h) {
        return;
    }

    g_lastLandscapePtr.store(landscape, std::memory_order_release);
    g_lastMapWidth.store(w, std::memory_order_release);
    g_lastMapHeight.store(h, std::memory_order_release);

    GetRenderPassBridgeClient().SetMapBounds(static_cast<float>(w), static_cast<float>(h));
}

void NotifyBlastCutoutMissionStartFinal(void* mission) noexcept {
    if (!g_installed.load(std::memory_order_acquire)) {
        return;
    }
    if (g_lifecycle.ShouldClearOnMissionStartFinal(mission)) {
        ClearRuntimeBlastState();
    }
}

void RegisterMissionSaveLoadObserver(MissionSaveObserverFn onSave, MissionLoadObserverFn onLoad) {
    if (!onSave && !onLoad) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_saveLoadObserversMutex);
    for (const auto& entry : g_saveLoadObservers) {
        if (entry.onSave == onSave && entry.onLoad == onLoad) {
            return;
        }
    }
    g_saveLoadObservers.push_back(MissionSaveLoadObserverEntry{onSave, onLoad});
}

void UnregisterMissionSaveLoadObserver(MissionSaveObserverFn onSave, MissionLoadObserverFn onLoad) {
    std::lock_guard<std::mutex> lock(g_saveLoadObserversMutex);
    g_saveLoadObservers.erase(
        std::remove_if(
            g_saveLoadObservers.begin(),
            g_saveLoadObservers.end(),
            [onSave, onLoad](const MissionSaveLoadObserverEntry& e) {
                return e.onSave == onSave && e.onLoad == onLoad;
            }
        ),
        g_saveLoadObservers.end()
    );
}

bool InstallBlastCutoutPatch(const Config& cfg) {
    if (!cfg.enabled) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    ApplyTerrainConfigAtomics(cfg.terrain);
    g_exeDir = QueryExecutableDirectoryW();
    g_iniPath = g_exeDir + L"\\soa_bw.ini";
    {
        std::lock_guard<std::mutex> lock(g_reloadMutex);
        g_lastIniCheckTickMs = GetTickCount64();
        g_lastIniWriteTime = QueryFileWriteTimeU64(g_iniPath);
    }

    g_fxTracker.Reset();
    g_lifecycle.Reset();
    ClearPendingStamps();
    ResetObservedLandscapeCache();

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto ex01Addr = ScanModuleSectionUnique(exeBase, sig::kFxEx01Tick.section, sig::kFxEx01Tick.pattern);
    const auto expPartAddr = ScanModuleSectionUnique(exeBase, sig::kFxExpPart01Tick.section, sig::kFxExpPart01Tick.pattern);
    const auto shellHitAddr = ScanModuleSectionUnique(exeBase, sig::kFxShellHitTick.section, sig::kFxShellHitTick.pattern);
    const auto fireShapeAddr = ScanModuleSectionUnique(exeBase, sig::kFxFireShape01Tick.section, sig::kFxFireShape01Tick.pattern);
    const auto fire01Addr = ScanModuleSectionUnique(exeBase, sig::kFxFire01Tick.section, sig::kFxFire01Tick.pattern);
    const auto saveAddr = ScanModuleSectionUnique(exeBase, sig::kMissionSave.section, sig::kMissionSave.pattern);
    const auto loadAddr = ScanModuleSectionUnique(exeBase, sig::kMissionLoad.section, sig::kMissionLoad.pattern);

    if (!ex01Addr && !expPartAddr && !shellHitAddr && !fireShapeAddr && !fire01Addr && !saveAddr && !loadAddr) {
        BW_LOG_WARN("BlastCutout: failed to resolve any FX ::Tick or Save/Load signatures.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    auto installOne = [](const std::optional<uintptr_t>& addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        if (!addr) {
            BW_LOG_WARN("BlastCutout: signature not found for %s.", label);
            return true;
        }
        void* const target = reinterpret_cast<void*>(*addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("BlastCutout: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("BlastCutout: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            MH_RemoveHook(target);
            targetSlot = nullptr;
            origAtomic.store(nullptr, std::memory_order_release);
            return false;
        }
        return true;
    };

    if (!installOne(ex01Addr, reinterpret_cast<void*>(&HookedFxEx01Tick), g_fxEx01TickTarget, g_origFxEx01Tick, "Ex01::Tick") ||
        !installOne(expPartAddr, reinterpret_cast<void*>(&HookedFxExpPart01Tick), g_fxExpPart01TickTarget, g_origFxExpPart01Tick, "ExpPart01::Tick") ||
        !installOne(shellHitAddr, reinterpret_cast<void*>(&HookedFxShellHitTick), g_fxShellHitTickTarget, g_origFxShellHitTick, "ShellHit::Tick") ||
        !installOne(fireShapeAddr, reinterpret_cast<void*>(&HookedFxFireShape01Tick), g_fxFireShape01TickTarget, g_origFxFireShape01Tick, "FireShape01::Tick") ||
        !installOne(fire01Addr, reinterpret_cast<void*>(&HookedFxFire01Tick), g_fxFire01TickTarget, g_origFxFire01Tick, "Fire01::Tick") ||
        !installOne(saveAddr, reinterpret_cast<void*>(&HookedMissionSave), g_missionSaveTarget, g_origMissionSave, "CY2KMission::SaveMission") ||
        !installOne(loadAddr, reinterpret_cast<void*>(&HookedMissionLoad), g_missionLoadTarget, g_origMissionLoad, "CY2KMission::LoadMission")) {
        UninstallBlastCutoutPatch();
        return false;
    }

    // Ensure MissionTracker is active even if other version.dll features are disabled,
    // so GetActiveMission() and OnMissionLifecycleChangedBlast always operate cleanly.
    InstallMissionTracker();
    RegisterMissionLifecycleCallback(&OnMissionLifecycleChangedBlast);
    RegisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndBlast);

    BW_LOG_INFO(
        "BlastCutout: active (Ex01=0x%08X, ExpPart01=0x%08X, ShellHit=0x%08X, FireShape01=0x%08X, Fire01=0x%08X, Save=0x%08X, Load=0x%08X, Cutout=%d, Scale=%.2f, Persist=%d).",
        ex01Addr ? static_cast<unsigned>(*ex01Addr) : 0u,
        expPartAddr ? static_cast<unsigned>(*expPartAddr) : 0u,
        shellHitAddr ? static_cast<unsigned>(*shellHitAddr) : 0u,
        fireShapeAddr ? static_cast<unsigned>(*fireShapeAddr) : 0u,
        fire01Addr ? static_cast<unsigned>(*fire01Addr) : 0u,
        saveAddr ? static_cast<unsigned>(*saveAddr) : 0u,
        loadAddr ? static_cast<unsigned>(*loadAddr) : 0u,
        cfg.terrain.grassBlastCutout ? 1 : 0,
        static_cast<double>(cfg.terrain.grassBlastRadiusScale),
        cfg.terrain.blastPersistence ? 1 : 0
    );
    return true;
}

void UninstallBlastCutoutPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    UnregisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndBlast);
    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChangedBlast);

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_missionLoadTarget, g_origMissionLoad);
    removeOne(g_missionSaveTarget, g_origMissionSave);
    removeOne(g_fxFire01TickTarget, g_origFxFire01Tick);
    removeOne(g_fxFireShape01TickTarget, g_origFxFireShape01Tick);
    removeOne(g_fxShellHitTickTarget, g_origFxShellHitTick);
    removeOne(g_fxExpPart01TickTarget, g_origFxExpPart01Tick);
    removeOne(g_fxEx01TickTarget, g_origFxEx01Tick);

    g_fxTracker.Reset();
    g_lifecycle.Reset();
    ClearPendingStamps();
    ResetObservedLandscapeCache();
    GetRenderPassBridgeClient().ClearBlastMask();
}

} // namespace bw
