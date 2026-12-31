#include "hook/patch_sound_volume.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"

#include <MinHook.h>
#include <intrin.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#pragma intrinsic(_ReturnAddress)

namespace bw {

namespace {

// Verified struct offsets (RU == EN v1.1.2.178):
// - [g_appGlobal] + 0xB4 -> COptions*
// - [COptions + 0x78] = VolMusic, [+0x7C] = VolSpeech, [+0x80] = VolSound
// - [CSoundBuffer + 0x08] = IDirectSoundBuffer*
// - [CSoundBuffer + 0x18] = savedVolumeDb
// - [CSoundBuffer + 0x1D] = isDuckedOrPaused
constexpr size_t kAppOptionsOffset = 0xB4u;
constexpr size_t kOptionsVolMusicOffset = 0x78u;
constexpr size_t kOptionsVolSpeechOffset = 0x7Cu;
constexpr size_t kOptionsVolSoundOffset = 0x80u;
constexpr size_t kSoundBufDsPtrOffset = 0x08u;
constexpr size_t kSoundBufSavedVolOffset = 0x18u;
constexpr size_t kSoundBufDuckedOffset = 0x1Du;
constexpr size_t kSoundMgrIsDuckingOffset = 0x2Du;
constexpr size_t kDsBufGetVolumeVtableOffset = 0x18u;

// Relative caller ranges around AoB-resolved anchors (identical offsets on RU & EN):
// - OptionsPanel preview PlayTestSound (0x50615C = kOptionsSoundSlider - 0x2D4) and
//   OnSoundSliderChanged (0x506470 = kOptionsSoundSlider + 0x40) pass VolSound directly.
// - CSoundManager::FadeOutAll (0x6A76E6 = ctor - 0x1FA) reads already-attenuated GetVolume() - 100.
// - CSoundManager::DuckAll (0x6A7828 = ctor - 0xB8) passes hardcoded -1326 (40%) -> MUST apply VolSound!
// - CSoundManager::UnduckAll (0x6A7878 = ctor - 0x68) restores saved base volume -> MUST apply VolSound!
// - g_soundMgrSlot (0x00880F9C RU / 0x00880FAC EN) sits at ctor - 0x19F (`8B 0D [disp32]`).
constexpr uintptr_t kOptionsPanelPreWindow = 0x390u;
constexpr uintptr_t kOptionsPanelPostWindow = 0x55u;
constexpr uintptr_t kSoundMgrFadePreStart = 0x280u;
constexpr uintptr_t kSoundMgrDuckPreStart = 0x130u;
constexpr uintptr_t kSoundMgrUnduckPreStart = 0x90u;
constexpr uintptr_t kSoundMgrMovEcxPreOffset = 0x19Fu;

using SoundBufferCtorFn = void*(__thiscall*)(
    void* self,
    int32_t soundId,
    void** outOwnerSlot,
    void* dsBuf,
    void* ds3dBuf,
    uint8_t isLooping
);
using SoundBufferReleaseFn = HRESULT(__thiscall*)(void* self);
using SoundBufferSetVolumeFn = HRESULT(__thiscall*)(void* self, int32_t volDb);
using OptionsSetVolumeFn = void(__thiscall*)(void* opts, uint32_t channel, int32_t volDb);
using DsBufGetVolumeFn = HRESULT(__stdcall*)(void* dsBuf, int32_t* outVolDb);

struct TrackedSoundBuffer {
    int32_t baseVolDb = 0;
    bool isPreview = false;
};

std::atomic<bool> g_installed{false};
std::atomic<uintptr_t> g_appGlobalSlot{0u};
std::atomic<uintptr_t> g_soundMgrGlobalSlot{0u};
std::atomic<uintptr_t> g_optionsSliderAddr{0u};
std::atomic<uintptr_t> g_soundBufCtorAddr{0u};
std::atomic<bool> g_loggedInitialVolumes{false};

void* g_soundBufCtorTarget = nullptr;
void* g_soundBufReleaseTarget = nullptr;
void* g_soundBufSetVolumeTarget = nullptr;
void* g_optionsSetVolumeTarget = nullptr;

std::atomic<SoundBufferCtorFn> g_origSoundBufCtor{nullptr};
std::atomic<SoundBufferReleaseFn> g_origSoundBufRelease{nullptr};
std::atomic<SoundBufferSetVolumeFn> g_origSoundBufSetVolume{nullptr};
std::atomic<OptionsSetVolumeFn> g_origOptionsSetVolume{nullptr};

std::mutex g_soundBufMutex;
std::unordered_map<void*, TrackedSoundBuffer> g_soundBufs;

bool SafeReadOptionVolumes(int32_t& outMusic, int32_t& outSpeech, int32_t& outSound) noexcept {
    const uintptr_t appSlot = g_appGlobalSlot.load(std::memory_order_acquire);
    if (appSlot == 0u) {
        return false;
    }
    __try {
        const auto* const app = *reinterpret_cast<const uint8_t* const*>(appSlot);
        if (!app) {
            return false;
        }
        const auto* const opts = *reinterpret_cast<const uint8_t* const*>(app + kAppOptionsOffset);
        if (!opts) {
            return false;
        }
        std::memcpy(&outMusic, opts + kOptionsVolMusicOffset, sizeof(outMusic));
        std::memcpy(&outSpeech, opts + kOptionsVolSpeechOffset, sizeof(outSpeech));
        std::memcpy(&outSound, opts + kOptionsVolSoundOffset, sizeof(outSound));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int32_t ReadCurrentMasterVolSound() noexcept {
    int32_t volMusic = 0;
    int32_t volSpeech = 0;
    int32_t volSound = 0;
    if (!SafeReadOptionVolumes(volMusic, volSpeech, volSound)) {
        return 0;
    }
    if (!g_loggedInitialVolumes.exchange(true, std::memory_order_acq_rel)) {
        BW_LOG_INFO(
            "SoundVolume: initial options VolMusic=%d VolSpeech=%d VolSound=%d (dB*100).",
            volMusic,
            volSpeech,
            volSound
        );
        if (volSpeech <= kDsbVolumeMin) {
            BW_LOG_WARN("SoundVolume: VolSpeech is muted (-10000); dialogue voice lines will be silent.");
        }
    }
    return std::clamp(volSound, kDsbVolumeMin, kDsbVolumeMax);
}

bool SafeReadDsBufferVolume(void* soundBuf, int32_t& outVolDb, bool& outIsDucked) noexcept {
    outVolDb = 0;
    outIsDucked = false;
    if (!soundBuf) {
        return false;
    }
    __try {
        const auto* const bufBytes = static_cast<const uint8_t*>(soundBuf);
        outIsDucked = (bufBytes[kSoundBufDuckedOffset] != 0u);
        void* const dsBuf = *reinterpret_cast<void* const*>(bufBytes + kSoundBufDsPtrOffset);
        if (!dsBuf) {
            return false;
        }
        const auto* const vtable = *reinterpret_cast<const uintptr_t* const*>(dsBuf);
        if (!vtable) {
            return false;
        }
        const auto getVol = reinterpret_cast<DsBufGetVolumeFn>(
            vtable[kDsBufGetVolumeVtableOffset / sizeof(uintptr_t)]);
        if (!getVol) {
            return false;
        }
        int32_t vol = 0;
        if (FAILED(getVol(dsBuf, &vol))) {
            return false;
        }
        outVolDb = std::clamp(vol, kDsbVolumeMin, kDsbVolumeMax);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeIsLiveUnduckedSoundBuffer(void* soundBuf) noexcept {
    if (!soundBuf) {
        return false;
    }
    __try {
        const auto* const bufBytes = static_cast<const uint8_t*>(soundBuf);
        if (bufBytes[kSoundBufDuckedOffset] != 0u) {
            return false;
        }
        void* const dsBuf = *reinterpret_cast<void* const*>(bufBytes + kSoundBufDsPtrOffset);
        return dsBuf != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void SafeApplyOrigSetVolume(SoundBufferSetVolumeFn origSetVol, void* soundBuf, int32_t volDb) noexcept {
    if (!origSetVol || !soundBuf) {
        return;
    }
    __try {
        (void)origSetVol(soundBuf, volDb);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // Ignore stale or concurrently torn-down buffer pointers.
    }
}

bool SafeIsSoundMgrDucking() noexcept {
    const uintptr_t mgrSlot = g_soundMgrGlobalSlot.load(std::memory_order_acquire);
    if (mgrSlot == 0u) {
        return false;
    }
    __try {
        const auto* const mgr = *reinterpret_cast<const uint8_t* const*>(mgrSlot);
        return mgr != nullptr && mgr[kSoundMgrIsDuckingOffset] != 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void SafeInitSoundBufSavedAndDucked(void* soundBuf, int32_t savedVolDb, bool markDucked) noexcept {
    if (!soundBuf) {
        return;
    }
    __try {
        auto* const bufBytes = static_cast<uint8_t*>(soundBuf);
        std::memcpy(bufBytes + kSoundBufSavedVolOffset, &savedVolDb, sizeof(savedVolDb));
        if (markDucked) {
            bufBytes[kSoundBufDuckedOffset] = 1u;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // Ignore unexpected layout.
    }
}

bool IsOptionsPanelCaller(uintptr_t retAddr) noexcept {
    const uintptr_t sliderAddr = g_optionsSliderAddr.load(std::memory_order_acquire);
    if (sliderAddr <= kOptionsPanelPreWindow) {
        return false;
    }
    return retAddr >= (sliderAddr - kOptionsPanelPreWindow) &&
           retAddr < (sliderAddr + kOptionsPanelPostWindow);
}

bool IsSoundMgrFadeCaller(uintptr_t retAddr) noexcept {
    const uintptr_t ctorAddr = g_soundBufCtorAddr.load(std::memory_order_acquire);
    if (ctorAddr <= kSoundMgrFadePreStart) {
        return false;
    }
    return retAddr >= (ctorAddr - kSoundMgrFadePreStart) &&
           retAddr < (ctorAddr - kSoundMgrDuckPreStart);
}

bool IsSoundMgrDuckCaller(uintptr_t retAddr) noexcept {
    const uintptr_t ctorAddr = g_soundBufCtorAddr.load(std::memory_order_acquire);
    if (ctorAddr <= kSoundMgrDuckPreStart) {
        return false;
    }
    return retAddr >= (ctorAddr - kSoundMgrDuckPreStart) &&
           retAddr < (ctorAddr - kSoundMgrUnduckPreStart);
}

bool IsSoundMgrUnduckCaller(uintptr_t retAddr) noexcept {
    const uintptr_t ctorAddr = g_soundBufCtorAddr.load(std::memory_order_acquire);
    if (ctorAddr <= kSoundMgrUnduckPreStart) {
        return false;
    }
    return retAddr >= (ctorAddr - kSoundMgrUnduckPreStart) &&
           retAddr < ctorAddr;
}

void* __fastcall HookedSoundBufferCtor(
    void* self,
    void* /*edx*/,
    int32_t soundId,
    void** outOwnerSlot,
    void* dsBuf,
    void* ds3dBuf,
    uint8_t isLooping
) {
    SoundBufferCtorFn orig = g_origSoundBufCtor.load(std::memory_order_acquire);
    if (!orig) {
        return self;
    }
    void* const result = orig(self, soundId, outOwnerSlot, dsBuf, ds3dBuf, isLooping);
    if (!result) {
        return result;
    }

    int32_t dsVolDb = 0;
    bool isDucked = false;
    (void)SafeReadDsBufferVolume(result, dsVolDb, isDucked);

    // Play3DSound (soundId != -1) pre-ducks newly created buffers to -10000 (looping) or
    // -1326 (one-shot) while speech ducking is active ([soundMgr + 0x2D] != 0) without setting
    // [buf + 0x1D] = 1. Keep un-ducked baseVolDb = 0 so UnduckAll restores audible volume,
    // mark [buf + 0x1D] = 1 so live slider drags don't prematurely un-duck it, and still apply
    // masterVol to the live ducked playback so muted VolSound stays completely silent.
    const bool spawnedDuringDuck = (soundId != -1) && SafeIsSoundMgrDucking();
    const int32_t trackedBaseVol = spawnedDuringDuck ? 0 : dsVolDb;

    {
        std::lock_guard<std::mutex> lock(g_soundBufMutex);
        g_soundBufs[result] = TrackedSoundBuffer{trackedBaseVol, false};
    }

    const int32_t masterVol = ReadCurrentMasterVolSound();
    const int32_t liveEffVol = CombineSoundVolumeDb(dsVolDb, masterVol);
    const int32_t unduckedEffVol = CombineSoundVolumeDb(trackedBaseVol, masterVol);

    if (!isDucked && (masterVol < 0 || spawnedDuringDuck)) {
        SoundBufferSetVolumeFn origSetVol = g_origSoundBufSetVolume.load(std::memory_order_acquire);
        SafeApplyOrigSetVolume(origSetVol, result, liveEffVol);
    }
    // Always initialize [buf + 0x18] (uninitialized in stock CSoundBuffer::ctor) and
    // mark [buf + 0x1D] = 1 when spawned during active speech ducking.
    SafeInitSoundBufSavedAndDucked(result, unduckedEffVol, spawnedDuringDuck);
    return result;
}

HRESULT __fastcall HookedSoundBufferRelease(void* self, void* /*edx*/) {
    if (self) {
        std::lock_guard<std::mutex> lock(g_soundBufMutex);
        g_soundBufs.erase(self);
    }
    SoundBufferReleaseFn orig = g_origSoundBufRelease.load(std::memory_order_acquire);
    return orig ? orig(self) : E_FAIL;
}

HRESULT __fastcall HookedSoundBufferSetVolume(void* self, void* /*edx*/, int32_t volDb) {
    SoundBufferSetVolumeFn orig = g_origSoundBufSetVolume.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    if (!self) {
        return orig(self, volDb);
    }

    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());

    if (IsOptionsPanelCaller(retAddr)) {
        {
            std::lock_guard<std::mutex> lock(g_soundBufMutex);
            g_soundBufs[self] = TrackedSoundBuffer{volDb, true};
        }
        return orig(self, volDb);
    }

    if (IsSoundMgrFadeCaller(retAddr)) {
        // FadeOutAll reads already-attenuated GetVolume() and steps down by -100 dB.
        return orig(self, volDb);
    }

    if (IsSoundMgrDuckCaller(retAddr)) {
        // DuckAll passes hardcoded -1326 (40%) for non-looping SFX; attenuate by VolSound
        // and never raise a quieter/muted buffer above its tracked base volume.
        int32_t baseVolDb = volDb;
        bool isPreview = false;
        bool found = false;
        {
            std::lock_guard<std::mutex> lock(g_soundBufMutex);
            const auto it = g_soundBufs.find(self);
            if (it != g_soundBufs.end()) {
                found = true;
                baseVolDb = it->second.baseVolDb;
                isPreview = it->second.isPreview;
            }
        }
        const int32_t masterVol = ReadCurrentMasterVolSound();
        const int32_t effectiveBase = (found && !isPreview) ? std::min(volDb, baseVolDb) : volDb;
        return orig(self, CombineSoundVolumeDb(effectiveBase, masterVol));
    }

    if (IsSoundMgrUnduckCaller(retAddr)) {
        int32_t baseVolDb = volDb;
        bool isPreview = false;
        bool found = false;
        {
            std::lock_guard<std::mutex> lock(g_soundBufMutex);
            const auto it = g_soundBufs.find(self);
            if (it != g_soundBufs.end()) {
                found = true;
                baseVolDb = it->second.baseVolDb;
                isPreview = it->second.isPreview;
            }
        }
        if (found && !isPreview) {
            return orig(self, CombineSoundVolumeDb(baseVolDb, ReadCurrentMasterVolSound()));
        }
        return orig(self, volDb);
    }

    bool isPreview = false;
    {
        std::lock_guard<std::mutex> lock(g_soundBufMutex);
        auto& entry = g_soundBufs[self];
        isPreview = entry.isPreview;
        if (!isPreview) {
            entry.baseVolDb = std::clamp(volDb, kDsbVolumeMin, kDsbVolumeMax);
        }
    }
    if (isPreview) {
        return orig(self, volDb);
    }
    return orig(self, CombineSoundVolumeDb(volDb, ReadCurrentMasterVolSound()));
}

void __fastcall HookedOptionsSetVolume(void* opts, void* /*edx*/, uint32_t channel, int32_t volDb) {
    OptionsSetVolumeFn orig = g_origOptionsSetVolume.load(std::memory_order_acquire);
    if (orig) {
        orig(opts, channel, volDb);
    }
    if (channel != 2u) {
        return;
    }

    SoundBufferSetVolumeFn origSetVol = g_origSoundBufSetVolume.load(std::memory_order_acquire);
    if (!origSetVol) {
        return;
    }

    std::vector<std::pair<void*, int32_t>> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_soundBufMutex);
        snapshot.reserve(g_soundBufs.size());
        for (const auto& kv : g_soundBufs) {
            if (!kv.second.isPreview) {
                snapshot.emplace_back(kv.first, kv.second.baseVolDb);
            }
        }
    }

    const int32_t clampedMaster = std::clamp(volDb, kDsbVolumeMin, kDsbVolumeMax);
    for (const auto& item : snapshot) {
        if (SafeIsLiveUnduckedSoundBuffer(item.first)) {
            SafeApplyOrigSetVolume(
                origSetVol,
                item.first,
                CombineSoundVolumeDb(item.second, clampedMaster)
            );
        }
    }
}

} // namespace

int32_t CombineSoundVolumeDb(int32_t baseVolDb, int32_t masterVolDb) noexcept {
    if (baseVolDb <= kDsbVolumeMin || masterVolDb <= kDsbVolumeMin) {
        return kDsbVolumeMin;
    }
    const int32_t clampedBase = std::clamp(baseVolDb, kDsbVolumeMin, kDsbVolumeMax);
    const int32_t clampedMaster = std::clamp(masterVolDb, kDsbVolumeMin, kDsbVolumeMax);
    return std::clamp(clampedBase + clampedMaster, kDsbVolumeMin, kDsbVolumeMax);
}

bool InstallSoundVolumePatch(const Config& cfg) {
    if (!cfg.enabled) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto ctorAddr =
        ScanModuleSectionUnique(exeBase, sig::kSoundBufferCtor.section, sig::kSoundBufferCtor.pattern);
    const auto releaseAddr =
        ScanModuleSectionUnique(exeBase, sig::kSoundBufferRelease.section, sig::kSoundBufferRelease.pattern);
    const auto setVolAddr =
        ScanModuleSectionUnique(exeBase, sig::kSoundBufferSetVolume.section, sig::kSoundBufferSetVolume.pattern);
    const auto optsSetVolAddr =
        ScanModuleSectionUnique(exeBase, sig::kOptionsSetVolume.section, sig::kOptionsSetVolume.pattern);
    const auto sliderAddr =
        ScanModuleSectionUnique(exeBase, sig::kOptionsSoundSlider.section, sig::kOptionsSoundSlider.pattern);

    uintptr_t resolvedAppSlot = 0u;
    if (sliderAddr) {
        const auto* const bytes = reinterpret_cast<const uint8_t*>(*sliderAddr);
        if (bytes[sig::kOptionsSoundSliderAppMovOpcodeOffset] == 0xA1u) {
            uint32_t slotVa = 0u;
            std::memcpy(&slotVa, bytes + sig::kOptionsSoundSliderAppSlotDispOffset, sizeof(slotVa));
            if (slotVa != 0u) {
                resolvedAppSlot = static_cast<uintptr_t>(slotVa);
            }
        }
    }

    uintptr_t resolvedSoundMgrSlot = 0u;
    if (ctorAddr && *ctorAddr > kSoundMgrMovEcxPreOffset) {
        const auto* const movBytes = reinterpret_cast<const uint8_t*>(*ctorAddr - kSoundMgrMovEcxPreOffset);
        if (movBytes[0] == 0x8Bu && movBytes[1] == 0x0Du) {
            uint32_t slotVa = 0u;
            std::memcpy(&slotVa, movBytes + 2u, sizeof(slotVa));
            if (slotVa != 0u) {
                resolvedSoundMgrSlot = static_cast<uintptr_t>(slotVa);
            }
        }
    }

    if (!ctorAddr || !releaseAddr || !setVolAddr || !optsSetVolAddr || !sliderAddr || resolvedAppSlot == 0u) {
        BW_LOG_WARN(
            "SoundVolume: failed to resolve required signatures (Ctor=%d, Rel=%d, SetVol=%d, OptsSetVol=%d, Slider=%d, AppSlot=0x%08X).",
            ctorAddr.has_value() ? 1 : 0,
            releaseAddr.has_value() ? 1 : 0,
            setVolAddr.has_value() ? 1 : 0,
            optsSetVolAddr.has_value() ? 1 : 0,
            sliderAddr.has_value() ? 1 : 0,
            static_cast<unsigned>(resolvedAppSlot)
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_appGlobalSlot.store(resolvedAppSlot, std::memory_order_release);
    g_soundMgrGlobalSlot.store(resolvedSoundMgrSlot, std::memory_order_release);
    g_optionsSliderAddr.store(*sliderAddr, std::memory_order_release);
    g_soundBufCtorAddr.store(*ctorAddr, std::memory_order_release);
    g_loggedInitialVolumes.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_soundBufMutex);
        g_soundBufs.clear();
    }

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("SoundVolume: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("SoundVolume: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            MH_RemoveHook(target);
            targetSlot = nullptr;
            origAtomic.store(nullptr, std::memory_order_release);
            return false;
        }
        return true;
    };

    if (!installOne(*setVolAddr, reinterpret_cast<void*>(&HookedSoundBufferSetVolume), g_soundBufSetVolumeTarget, g_origSoundBufSetVolume, "CSoundBuffer::SetVolume") ||
        !installOne(*ctorAddr, reinterpret_cast<void*>(&HookedSoundBufferCtor), g_soundBufCtorTarget, g_origSoundBufCtor, "CSoundBuffer::ctor") ||
        !installOne(*releaseAddr, reinterpret_cast<void*>(&HookedSoundBufferRelease), g_soundBufReleaseTarget, g_origSoundBufRelease, "CSoundBuffer::Release") ||
        !installOne(*optsSetVolAddr, reinterpret_cast<void*>(&HookedOptionsSetVolume), g_optionsSetVolumeTarget, g_origOptionsSetVolume, "COptions::SetVolume")) {
        UninstallSoundVolumePatch();
        return false;
    }

    BW_LOG_INFO(
        "SoundVolume: VolSound master SFX fix active (Ctor=0x%08X, Release=0x%08X, SetVol=0x%08X, OptsSetVol=0x%08X, AppSlot=0x%08X).",
        static_cast<unsigned>(*ctorAddr),
        static_cast<unsigned>(*releaseAddr),
        static_cast<unsigned>(*setVolAddr),
        static_cast<unsigned>(*optsSetVolAddr),
        static_cast<unsigned>(resolvedAppSlot)
    );
    return true;
}

void UninstallSoundVolumePatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_optionsSetVolumeTarget, g_origOptionsSetVolume);
    removeOne(g_soundBufReleaseTarget, g_origSoundBufRelease);
    removeOne(g_soundBufCtorTarget, g_origSoundBufCtor);
    removeOne(g_soundBufSetVolumeTarget, g_origSoundBufSetVolume);

    g_appGlobalSlot.store(0u, std::memory_order_release);
    g_soundMgrGlobalSlot.store(0u, std::memory_order_release);
    g_optionsSliderAddr.store(0u, std::memory_order_release);
    g_soundBufCtorAddr.store(0u, std::memory_order_release);
    g_loggedInitialVolumes.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_soundBufMutex);
        g_soundBufs.clear();
    }
}

} // namespace bw
