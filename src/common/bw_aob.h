#pragma once

#include <cstddef>
#include <cstdint>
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

} // namespace bw
