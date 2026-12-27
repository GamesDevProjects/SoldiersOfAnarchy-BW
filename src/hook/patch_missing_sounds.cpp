#include "hook/patch_missing_sounds.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <mutex>
#include <unordered_set>

namespace bw {

namespace {

using OpenResourceFn = void*(__thiscall*)(void* self, const char* filename, uint32_t allowFallback);

std::atomic<bool> g_installed{false};
std::atomic<bool> g_fixMissingSoundsEnabled{false};

void* g_openResourceTarget = nullptr;
std::atomic<OpenResourceFn> g_origOpenResource{nullptr};

std::mutex g_loggedRemapsMutex;
std::unordered_set<std::string> g_loggedRemaps;

thread_local bool t_inMissingSoundFallback = false;

constexpr char AsciiLower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (AsciiLower(a[i]) != AsciiLower(b[i])) return false;
    }
    return true;
}

std::optional<uint8_t> TranslateGermanByte(uint8_t b) {
    switch (b) {
        // CP1252 -> CP437
        case 0xE4: return uint8_t{0x84}; // a-umlaut
        case 0xF6: return uint8_t{0x94}; // o-umlaut
        case 0xFC: return uint8_t{0x81}; // u-umlaut
        case 0xC4: return uint8_t{0x8E}; // A-umlaut
        case 0xD6: return uint8_t{0x99}; // O-umlaut
        case 0xDC: return uint8_t{0x9A}; // U-umlaut
        case 0xDF: return uint8_t{0xE1}; // eszett
        // CP437 -> CP1252
        case 0x84: return uint8_t{0xE4}; // a-umlaut
        case 0x94: return uint8_t{0xF6}; // o-umlaut
        case 0x81: return uint8_t{0xFC}; // u-umlaut
        case 0x8E: return uint8_t{0xC4}; // A-umlaut
        case 0x99: return uint8_t{0xD6}; // O-umlaut
        case 0x9A: return uint8_t{0xDC}; // U-umlaut
        case 0xE1: return uint8_t{0xDF}; // eszett
        default:   return std::nullopt;
    }
}

std::string FormatPathForLog(std::string_view path) {
    std::string out;
    out.reserve(path.size());
    constexpr char kHex[] = "0123456789ABCDEF";
    for (char ch : path) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte >= 0x20 && byte <= 0x7E) {
            out.push_back(ch);
        } else {
            out.push_back('\\');
            out.push_back('x');
            out.push_back(kHex[(byte >> 4) & 0x0F]);
            out.push_back(kHex[byte & 0x0F]);
        }
    }
    return out;
}

void LogUniqueRemap(
    MissingSoundRemapKind kind,
    std::string_view originalPath,
    std::string_view resolvedPath
) {
    std::string key;
    key.reserve(originalPath.size() + 1 + resolvedPath.size());
    key.append(originalPath);
    key.push_back('\0');
    key.append(resolvedPath);

    bool inserted = false;
    {
        std::lock_guard<std::mutex> lock(g_loggedRemapsMutex);
        inserted = g_loggedRemaps.insert(std::move(key)).second;
    }
    if (!inserted) {
        return;
    }

    const char* kindLabel = (kind == MissingSoundRemapKind::ExplosionAlias) ? "alias" : "encoding";
    const std::string origFormatted = FormatPathForLog(originalPath);
    const std::string resolvedFormatted = FormatPathForLog(resolvedPath);
    BW_LOG_INFO(
        "MissingSounds: remapped (%s) '%s' -> '%s'.",
        kindLabel,
        origFormatted.c_str(),
        resolvedFormatted.c_str()
    );
}

void* InvokeOrigOpenResource(
    void* self,
    const char* filename,
    uint32_t allowFallback,
    void* ctx
) {
    auto* origPtr = static_cast<OpenResourceFn*>(ctx);
    return (*origPtr)(self, filename, allowFallback);
}

void* __fastcall HookedOpenResource(
    void* self,
    void* /*edx*/,
    const char* filename,
    uint32_t allowFallback
) {
    OpenResourceFn orig = g_origOpenResource.load(std::memory_order_acquire);
    if (!orig) {
        return nullptr;
    }

    // Fast path: return immediately on archive hit with zero extra overhead.
    void* const direct = orig(self, filename, allowFallback);
    if (direct != nullptr) {
        return direct;
    }

    if (!g_fixMissingSoundsEnabled.load(std::memory_order_acquire)) {
        return nullptr;
    }

    const MissingSoundFallbackResult fallback = TryMissingSoundFallback(
        self,
        filename,
        allowFallback,
        &InvokeOrigOpenResource,
        &orig
    );
    if (fallback.resource != nullptr && filename != nullptr) {
        LogUniqueRemap(fallback.kind, filename, fallback.resolvedPath);
    }
    return fallback.resource;
}

} // namespace

bool IsWavPath(std::string_view path) {
    if (path.size() < 4) return false;
    return EqualsIgnoreCaseAscii(path.substr(path.size() - 4), ".wav");
}

std::optional<std::string> ResolveExplosionSoundAlias(std::string_view path) {
    if (path.empty()) return std::nullopt;

    const size_t sep = path.find_last_of("/\\");
    const std::string_view prefix =
        (sep == std::string_view::npos) ? std::string_view{} : path.substr(0, sep + 1);
    const std::string_view base =
        (sep == std::string_view::npos) ? path : path.substr(sep + 1);

    constexpr std::string_view kOldStem = "explosion_house_";
    constexpr std::string_view kExt = ".wav";
    constexpr size_t kExpectedLen = kOldStem.size() + 1 + kExt.size(); // 21
    if (base.size() != kExpectedLen) return std::nullopt;

    if (!EqualsIgnoreCaseAscii(base.substr(0, kOldStem.size()), kOldStem)) return std::nullopt;

    const char digit = base[kOldStem.size()];
    if (digit < '1' || digit > '5') return std::nullopt;

    if (!EqualsIgnoreCaseAscii(base.substr(kOldStem.size() + 1), kExt)) return std::nullopt;

    std::string out;
    out.reserve(prefix.size() + 24);
    out.append(prefix);
    out.append("ex_stadthaus_gross_");
    out.push_back(digit);
    out.append(".wav");
    return out;
}

std::optional<std::string> BuildAlternateGermanEncoding(std::string_view path) {
    if (path.empty()) return std::nullopt;

    std::string out;
    bool changed = false;
    for (size_t i = 0; i < path.size(); ++i) {
        const auto byte = static_cast<uint8_t>(path[i]);
        if (const auto mapped = TranslateGermanByte(byte)) {
            if (!changed) {
                out.reserve(path.size());
                out.append(path.substr(0, i));
                changed = true;
            }
            out.push_back(static_cast<char>(*mapped));
        } else if (changed) {
            out.push_back(path[i]);
        }
    }

    if (!changed) return std::nullopt;
    return out;
}

MissingSoundFallbackResult TryMissingSoundFallback(
    void* self,
    const char* filename,
    uint32_t allowFallback,
    OpenResourceLookupFn lookup,
    void* ctx
) {
    MissingSoundFallbackResult out{};
    if (!filename || !lookup) {
        return out;
    }

    if (t_inMissingSoundFallback) {
        return out;
    }

    const std::string_view origPath(filename);
    if (!IsWavPath(origPath)) {
        return out;
    }

    struct ScopedReentrancyGuard {
        bool& flag;
        explicit ScopedReentrancyGuard(bool& f) : flag(f) { flag = true; }
        ~ScopedReentrancyGuard() { flag = false; }
    } guard(t_inMissingSoundFallback);

    if (auto alias = ResolveExplosionSoundAlias(origPath)) {
        if (void* hit = lookup(self, alias->c_str(), allowFallback, ctx)) {
            out.resource = hit;
            out.kind = MissingSoundRemapKind::ExplosionAlias;
            out.resolvedPath = std::move(*alias);
            return out;
        }
    }

    if (auto alt = BuildAlternateGermanEncoding(origPath)) {
        if (void* hit = lookup(self, alt->c_str(), allowFallback, ctx)) {
            out.resource = hit;
            out.kind = MissingSoundRemapKind::GermanEncoding;
            out.resolvedPath = std::move(*alt);
            return out;
        }
    }

    return out;
}

bool InstallMissingSoundsPatch(const Config& cfg) {
    if (!cfg.fixMissingSounds) {
        BW_LOG_INFO("MissingSounds: disabled via soa_bw.ini ([QoL] FixMissingSounds=0).");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto archiveOpenAddr =
        ScanModuleSectionUnique(exeBase, sig::kArchiveOpen.section, sig::kArchiveOpen.pattern);
    if (!archiveOpenAddr) {
        BW_LOG_WARN("MissingSounds: failed to resolve ARCHIVE_OPEN signature.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_loggedRemapsMutex);
        g_loggedRemaps.clear();
    }
    g_fixMissingSoundsEnabled.store(true, std::memory_order_release);

    void* const target = reinterpret_cast<void*>(*archiveOpenAddr);
    void* origOpenResource = nullptr;
    const MH_STATUS createSt = MH_CreateHook(
        target,
        reinterpret_cast<void*>(&HookedOpenResource),
        &origOpenResource
    );
    if (createSt != MH_OK) {
        BW_LOG_ERROR("MissingSounds: MH_CreateHook(OpenResource) failed: %d", static_cast<int>(createSt));
        UninstallMissingSoundsPatch();
        return false;
    }

    g_openResourceTarget = target;
    g_origOpenResource.store(
        reinterpret_cast<OpenResourceFn>(origOpenResource),
        std::memory_order_release
    );

    const MH_STATUS enableSt = MH_EnableHook(target);
    if (enableSt != MH_OK) {
        BW_LOG_ERROR("MissingSounds: MH_EnableHook(OpenResource) failed: %d", static_cast<int>(enableSt));
        UninstallMissingSoundsPatch();
        return false;
    }

    BW_LOG_INFO(
        "MissingSounds: OpenResource hook installed (addr=0x%08X).",
        static_cast<unsigned>(*archiveOpenAddr)
    );
    return true;
}

void UninstallMissingSoundsPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    if (g_openResourceTarget) {
        MH_DisableHook(g_openResourceTarget);
        MH_RemoveHook(g_openResourceTarget);
        g_openResourceTarget = nullptr;
    }
    g_origOpenResource.store(nullptr, std::memory_order_release);
    g_fixMissingSoundsEnabled.store(false, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(g_loggedRemapsMutex);
        g_loggedRemaps.clear();
    }
}

} // namespace bw
