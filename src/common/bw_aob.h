#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace bw {

struct AoBPattern {
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> mask; // 1 = exact match, 0 = wildcard ("?" or "??")
};

struct SectionSpan {
    const uint8_t* start = nullptr;
    size_t size = 0;
};

struct PeFileSection {
    uint32_t imageBase = 0;
    uint32_t virtualAddress = 0;
    uint32_t rawOffset = 0;
    std::vector<uint8_t> bytes;
};

// Parses a hex pattern such as "55 8B EC ?? 68 ? ? ? ?".
std::optional<AoBPattern> ParseAoBPattern(std::string_view pattern);

// Scans a contiguous memory span and returns all matching addresses.
std::vector<uintptr_t> ScanSpan(const uint8_t* data, size_t size, const AoBPattern& pattern);

// Returns a unique match in a memory span, or std::nullopt if 0 or >1 matches.
std::optional<uintptr_t> ScanUnique(const uint8_t* data, size_t size, std::string_view pattern);

// Looks up a PE section (e.g. ".text", ".rdata", ".data") inside a loaded module.
std::optional<SectionSpan> FindModuleSection(void* moduleBase, std::string_view sectionName);

// Scans a named PE section of a loaded module for a unique AoB pattern.
std::optional<uintptr_t> ScanModuleSectionUnique(
    void* moduleBase,
    std::string_view sectionName,
    std::string_view pattern
);

// Searches for an ASCII string literal inside a named PE section.
std::optional<uintptr_t> FindStringInSection(
    void* moduleBase,
    std::string_view sectionName,
    std::string_view needle
);

// Loads a named PE32 section (e.g. ".text", ".rdata", ".data") from an offline file on disk.
std::optional<PeFileSection> LoadPeFileSection(
    const std::filesystem::path& pePath,
    std::string_view sectionName
);

// Counts AoB matches inside an already-loaded offline PE32 section.
// Returns std::nullopt if the pattern syntax is invalid.
std::optional<size_t> CountPeFileSectionMatches(
    const PeFileSection& section,
    std::string_view pattern
);

// Loads a named PE32 section from disk and counts AoB matches.
// Returns std::nullopt if the PE/section cannot be loaded or the pattern syntax is invalid.
std::optional<size_t> CountPeFileSectionMatches(
    const std::filesystem::path& pePath,
    std::string_view sectionName,
    std::string_view pattern
);

// Scans an already-loaded offline PE32 section for a unique AoB match.
// Returns the matched Virtual Address (imageBase + virtualAddress + offset), or std::nullopt.
std::optional<uint32_t> ScanPeFileSectionUnique(
    const PeFileSection& section,
    std::string_view pattern
);

// Loads a named PE32 section from disk and returns the unique matched Virtual Address,
// or std::nullopt if loading fails, pattern syntax is invalid, or match count != 1.
std::optional<uint32_t> ScanPeFileSectionUnique(
    const std::filesystem::path& pePath,
    std::string_view sectionName,
    std::string_view pattern
);

} // namespace bw
