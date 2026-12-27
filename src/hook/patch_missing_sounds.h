#pragma once

#include "common/bw_config.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace bw {

enum class MissingSoundRemapKind {
    None,
    ExplosionAlias,
    GermanEncoding,
};

struct MissingSoundFallbackResult {
    void* resource = nullptr;
    MissingSoundRemapKind kind = MissingSoundRemapKind::None;
    std::string resolvedPath;
};

using OpenResourceLookupFn = void* (*)(void* self, const char* filename, uint32_t allowFallback, void* ctx);

// Returns true if path ends with ".wav" (ASCII case-insensitive).
bool IsWavPath(std::string_view path);

// Maps basename "explosion_house_[1-5].wav" (ASCII case-insensitive) to
// "ex_stadthaus_gross_[1-5].wav" while preserving the original directory prefix
// (supporting both '/' and '\\' separators). Returns std::nullopt otherwise.
std::optional<std::string> ResolveExplosionSoundAlias(std::string_view path);

// Translates German umlauts and eszett between CP1252 and CP437 in both directions:
//   ae (0xE4 <-> 0x84), oe (0xF6 <-> 0x94), ue (0xFC <-> 0x81),
//   AE (0xC4 <-> 0x8E), OE (0xD6 <-> 0x99), UE (0xDC <-> 0x9A),
//   ss (0xDF <-> 0xE1).
// Returns std::nullopt if path contains none of those bytes.
std::optional<std::string> BuildAlternateGermanEncoding(std::string_view path);

// Attempts miss-only .wav fallback lookups while preserving self and allowFallback:
//   1. Explosion house alias (explosion_house_[1-5].wav -> ex_stadthaus_gross_[1-5].wav).
//   2. CP1252 <-> CP437 German umlaut/eszett byte translation.
// Guarded by a thread-local reentrancy flag so nested OpenResource calls never recurse.
MissingSoundFallbackResult TryMissingSoundFallback(
    void* self,
    const char* filename,
    uint32_t allowFallback,
    OpenResourceLookupFn lookup,
    void* ctx
);

// Installs the MinHook on OpenResource (ARCHIVE_OPEN) when cfg.fixMissingSounds is true.
// Returns true if the hook was installed, false if disabled or resolution/hooking failed.
bool InstallMissingSoundsPatch(const Config& cfg);

// Restores OpenResource if hooked.
void UninstallMissingSoundsPatch();

} // namespace bw
