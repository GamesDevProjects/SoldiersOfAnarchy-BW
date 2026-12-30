#include "hook/patch_pbr_bridge.h"

#include "common/bw_aob.h"
#include "common/bw_dx7_bridge_abi.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_runtime.h"
#include "hook/patch_render_pass.h"
#include "hook/patch_skinned_char.h"

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace bw {

namespace {

using LoadTextureFn = HRESULT(__thiscall*)(
    void* self,
    const char* filename,
    void* stream,
    void** outSurface,
    uint32_t flags,
    uint32_t generateMips
);

// MSVC6 std::string layout used by retail soa.exe: { _Al, _Ptr (+0x04), _Len (+0x08), _Res (+0x0C) }.
struct Msvc6StringView {
    uint32_t allocatorPad;
    const char* ptr;
    uint32_t len;
    uint32_t cap;
};

using ObjectsMgrLoadObjectFn = HRESULT(__thiscall*)(
    void* self,
    const Msvc6StringView* diff3dPath,
    uint32_t arg2,
    uint32_t* outObjId
);

using MeshCtorFn = void*(__thiscall*)(void* self);
using MeshDtorFn = void(__thiscall*)(void* self);
using MeshRenderFn = HRESULT(__thiscall*)(void* self);
using MeshCloneFn = HRESULT(__thiscall*)(void* self, void** outClone);

std::atomic<bool> g_installed{false};

void* g_loadTextureTarget = nullptr;
void* g_loadObjectTarget = nullptr;
void* g_meshCtorTarget = nullptr;
void* g_meshDtorTarget = nullptr;
void* g_meshRenderTarget = nullptr;
void* g_meshCloneTarget = nullptr;

std::atomic<LoadTextureFn> g_origLoadTexture{nullptr};
std::atomic<ObjectsMgrLoadObjectFn> g_origLoadObject{nullptr};
std::atomic<MeshCtorFn> g_origMeshCtor{nullptr};
std::atomic<MeshDtorFn> g_origMeshDtor{nullptr};
std::atomic<MeshRenderFn> g_origMeshRender{nullptr};
std::atomic<MeshCloneFn> g_origMeshClone{nullptr};

std::mutex g_meshTagMapMutex;
std::unordered_map<const void*, uint32_t> g_meshTagMap;

thread_local uint32_t t_loadingModelTagHash = 0u;

void RegisterMeshTag(const void* meshPtr, uint32_t tagHash) noexcept {
    if (!meshPtr || tagHash == 0u) {
        return;
    }
    try {
        std::lock_guard<std::mutex> lock(g_meshTagMapMutex);
        g_meshTagMap[meshPtr] = tagHash;
    } catch (...) {
    }
}

void UnregisterMeshTag(const void* meshPtr) noexcept {
    if (!meshPtr) {
        return;
    }
    try {
        std::lock_guard<std::mutex> lock(g_meshTagMapMutex);
        g_meshTagMap.erase(meshPtr);
    } catch (...) {
    }
}

uint32_t LookupMeshTag(const void* meshPtr) noexcept {
    if (!meshPtr) {
        return 0u;
    }
    std::lock_guard<std::mutex> lock(g_meshTagMapMutex);
    const auto it = g_meshTagMap.find(meshPtr);
    return (it != g_meshTagMap.end()) ? it->second : 0u;
}

const char* SafeReadMsvc6String(const Msvc6StringView* s) noexcept {
    if (!s || !s->ptr || s->len == 0u || s->len > 512u) {
        return nullptr;
    }
    return s->ptr;
}

HRESULT __fastcall HookedLoadTexture(
    void* self,
    void* /*edx*/,
    const char* filename,
    void* stream,
    void** outSurface,
    uint32_t flags,
    uint32_t generateMips
) {
    LoadTextureFn orig = g_origLoadTexture.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    const HRESULT hr = orig(self, filename, stream, outSurface, flags, generateMips);
    if (SUCCEEDED(hr) && outSurface && *outSurface && filename && filename[0] != '\0') {
        GetRenderPassBridgeClient().TagTextureSurface(*outSurface, filename);
    }
    return hr;
}

HRESULT __fastcall HookedObjectsMgrLoadObject(
    void* self,
    void* /*edx*/,
    const Msvc6StringView* diff3dPath,
    uint32_t arg2,
    uint32_t* outObjId
) {
    ObjectsMgrLoadObjectFn orig = g_origLoadObject.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    const uint32_t prevTag = t_loadingModelTagHash;
    const char* pathStr = SafeReadMsvc6String(diff3dPath);
    if (pathStr) {
        t_loadingModelTagHash = ComputeDiff3dModelTagHash(pathStr);
    }
    const HRESULT hr = orig(self, diff3dPath, arg2, outObjId);
    t_loadingModelTagHash = prevTag;
    return hr;
}

void* __fastcall HookedMeshCtor(void* self, void* /*edx*/) {
    MeshCtorFn orig = g_origMeshCtor.load(std::memory_order_acquire);
    void* res = orig ? orig(self) : self;
    const uint32_t tag = t_loadingModelTagHash;
    if (res && tag != 0u) {
        RegisterMeshTag(res, tag);
    }
    return res;
}

void __fastcall HookedMeshDtor(void* self, void* /*edx*/) {
    UnregisterMeshTag(self);
    MeshDtorFn orig = g_origMeshDtor.load(std::memory_order_acquire);
    if (orig) {
        orig(self);
    }
}

HRESULT __fastcall HookedMeshClone(void* self, void* /*edx*/, void** outClone) {
    MeshCloneFn orig = g_origMeshClone.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    const uint32_t srcTag = LookupMeshTag(self);
    const uint32_t prevTag = t_loadingModelTagHash;
    if (srcTag != 0u) {
        t_loadingModelTagHash = srcTag;
    }
    const HRESULT hr = orig(self, outClone);
    t_loadingModelTagHash = prevTag;
    if (SUCCEEDED(hr) && srcTag != 0u && outClone && *outClone) {
        RegisterMeshTag(*outClone, srcTag);
    }
    return hr;
}

HRESULT __fastcall HookedMeshRender(void* self, void* /*edx*/) {
    if (IsCharVanillaMeshSuppressed()) {
        return S_OK;
    }
    MeshRenderFn orig = g_origMeshRender.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    const uint32_t tag = LookupMeshTag(self);
    const bool tagCharVanilla = IsCharVanillaMeshTagging();
    if (tag == 0u && !tagCharVanilla) {
        return orig(self);
    }
    RenderPassBridgeClient& client = GetRenderPassBridgeClient();
    const uint32_t prevModelTag = (tag != 0u) ? client.PushModelTag(tag) : 0u;
    const bool prevCharVanillaTag = tagCharVanilla ? client.PushCharVanillaTag(true) : false;
    const HRESULT hr = orig(self);
    if (tagCharVanilla) {
        client.RestoreCharVanillaTag(prevCharVanillaTag);
    }
    if (tag != 0u) {
        client.RestoreModelTag(prevModelTag);
    }
    return hr;
}

void OnMissionLifecycleChangedPbrCache(void* previousMission, void* currentMission) {
    if (!g_installed.load(std::memory_order_acquire)) {
        return;
    }
    if (ShouldClearAssetCachesOnMissionLifecycle(previousMission, currentMission)) {
        GetRenderPassBridgeClient().ClearAssetCaches();
    }
}

} // namespace

std::string NormalizeDiff3dModelStem(const char* path) {
    if (!path || path[0] == '\0') {
        return {};
    }
    std::string s;
    s.reserve(64);
    for (size_t i = 0u; path[i] != '\0' && i < 260u; ++i) {
        unsigned char c = static_cast<unsigned char>(path[i]);
        if (c == '\\') {
            s.push_back('/');
        } else if (c >= 'A' && c <= 'Z') {
            s.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            s.push_back(static_cast<char>(c));
        }
    }
    const size_t slash = s.find_last_of('/');
    if (slash != std::string::npos) {
        s.erase(0, slash + 1u);
    }
    constexpr const char* kExt = ".diff3d";
    constexpr size_t kExtLen = 7u;
    if (s.size() > kExtLen && s.compare(s.size() - kExtLen, kExtLen, kExt) == 0) {
        s.erase(s.size() - kExtLen);
    }
    // Strip live LOD suffix (_h, _m, _l) while preserving _ex wrecks and other suffixes.
    if (s.size() > 2u && s[s.size() - 2u] == '_') {
        const char tail = s.back();
        if (tail == 'h' || tail == 'm' || tail == 'l') {
            s.erase(s.size() - 2u);
        }
    }
    return s;
}

uint32_t ComputeDiff3dModelTagHash(const char* path) {
    const std::string stem = NormalizeDiff3dModelStem(path);
    if (stem.empty()) {
        return 0u;
    }
    return dx7_bridge::HashModelTagAscii(stem.data(), stem.size());
}

bool InstallPbrBridgePatch(const Config& cfg) {
    if (!cfg.enabled) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto loadTexAddr =
        ScanModuleSectionUnique(exeBase, sig::kLoadTextureFromStream.section, sig::kLoadTextureFromStream.pattern);
    const auto loadObjAddr =
        ScanModuleSectionUnique(exeBase, sig::kObjectsMgrLoadObject.section, sig::kObjectsMgrLoadObject.pattern);
    const auto meshCtorAddr =
        ScanModuleSectionUnique(exeBase, sig::kMesh3dCtor.section, sig::kMesh3dCtor.pattern);
    const auto meshDtorAddr =
        ScanModuleSectionUnique(exeBase, sig::kMesh3dDtor.section, sig::kMesh3dDtor.pattern);
    const auto meshRenderAddr =
        ScanModuleSectionUnique(exeBase, sig::kMesh3dRender.section, sig::kMesh3dRender.pattern);
    const auto meshCloneAddr =
        ScanModuleSectionUnique(exeBase, sig::kMesh3dClone.section, sig::kMesh3dClone.pattern);

    if (!loadTexAddr || !loadObjAddr || !meshCtorAddr || !meshDtorAddr || !meshRenderAddr || !meshCloneAddr) {
        BW_LOG_WARN(
            "PbrBridge: failed to resolve required signatures (LoadTex=%d, LoadObj=%d, Ctor=%d, Dtor=%d, Render=%d, Clone=%d).",
            loadTexAddr.has_value() ? 1 : 0,
            loadObjAddr.has_value() ? 1 : 0,
            meshCtorAddr.has_value() ? 1 : 0,
            meshDtorAddr.has_value() ? 1 : 0,
            meshRenderAddr.has_value() ? 1 : 0,
            meshCloneAddr.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("PbrBridge: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("PbrBridge: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            return false;
        }
        return true;
    };

    if (!installOne(*loadTexAddr, reinterpret_cast<void*>(&HookedLoadTexture), g_loadTextureTarget, g_origLoadTexture, "CDXApp::LoadTexture") ||
        !installOne(*loadObjAddr, reinterpret_cast<void*>(&HookedObjectsMgrLoadObject), g_loadObjectTarget, g_origLoadObject, "objectsMgr::LoadObject") ||
        !installOne(*meshCtorAddr, reinterpret_cast<void*>(&HookedMeshCtor), g_meshCtorTarget, g_origMeshCtor, "Mesh3d::ctor") ||
        !installOne(*meshDtorAddr, reinterpret_cast<void*>(&HookedMeshDtor), g_meshDtorTarget, g_origMeshDtor, "Mesh3d::dtor") ||
        !installOne(*meshCloneAddr, reinterpret_cast<void*>(&HookedMeshClone), g_meshCloneTarget, g_origMeshClone, "Mesh3d::Clone") ||
        !installOne(*meshRenderAddr, reinterpret_cast<void*>(&HookedMeshRender), g_meshRenderTarget, g_origMeshRender, "Mesh3d::Render")) {
        UninstallPbrBridgePatch();
        return false;
    }

    // Ensure MissionTracker is active even if other version.dll features are disabled,
    // so mission exit/swap always requests deferred D3D11 asset cache clearing.
    InstallMissionTracker();
    RegisterMissionLifecycleCallback(&OnMissionLifecycleChangedPbrCache);

    BW_LOG_INFO(
        "PbrBridge: hooks installed (LoadTex=0x%08X, LoadObj=0x%08X, Ctor=0x%08X, Dtor=0x%08X, Clone=0x%08X, Render=0x%08X).",
        static_cast<unsigned>(*loadTexAddr),
        static_cast<unsigned>(*loadObjAddr),
        static_cast<unsigned>(*meshCtorAddr),
        static_cast<unsigned>(*meshDtorAddr),
        static_cast<unsigned>(*meshCloneAddr),
        static_cast<unsigned>(*meshRenderAddr)
    );
    return true;
}

void UninstallPbrBridgePatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChangedPbrCache);

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_meshRenderTarget, g_origMeshRender);
    removeOne(g_meshCloneTarget, g_origMeshClone);
    removeOne(g_meshDtorTarget, g_origMeshDtor);
    removeOne(g_meshCtorTarget, g_origMeshCtor);
    removeOne(g_loadObjectTarget, g_origLoadObject);
    removeOne(g_loadTextureTarget, g_origLoadTexture);

    {
        std::lock_guard<std::mutex> lock(g_meshTagMapMutex);
        g_meshTagMap.clear();
    }
}

bool IsPbrBridgeInstalled() noexcept {
    return g_installed.load(std::memory_order_acquire);
}

} // namespace bw
