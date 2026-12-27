#include "common/bw_aob.h"

#include <windows.h>

#include <cstring>

namespace bw {

namespace {

int HexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

} // namespace

std::optional<AoBPattern> ParseAoBPattern(std::string_view pattern) {
    AoBPattern out;
    size_t i = 0;
    while (i < pattern.size()) {
        while (i < pattern.size() && (pattern[i] == ' ' || pattern[i] == '\t' || pattern[i] == '\r' || pattern[i] == '\n')) {
            ++i;
        }
        if (i >= pattern.size()) break;

        if (pattern[i] == '?') {
            out.bytes.push_back(0);
            out.mask.push_back(0);
            ++i;
            if (i < pattern.size() && pattern[i] == '?') ++i;
            continue;
        }

        if (i + 1 >= pattern.size()) return std::nullopt;
        const int hi = HexValue(pattern[i]);
        const int lo = HexValue(pattern[i + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;

        out.bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
        out.mask.push_back(1);
        i += 2;
    }

    if (out.bytes.empty()) return std::nullopt;
    return out;
}

std::vector<uintptr_t> ScanSpan(const uint8_t* data, size_t size, const AoBPattern& pattern) {
    std::vector<uintptr_t> hits;
    const size_t patLen = pattern.bytes.size();
    if (!data || patLen == 0 || size < patLen) return hits;

    const size_t limit = size - patLen;
    for (size_t i = 0; i <= limit; ++i) {
        bool match = true;
        for (size_t j = 0; j < patLen; ++j) {
            if (pattern.mask[j] && data[i + j] != pattern.bytes[j]) {
                match = false;
                break;
            }
        }
        if (match) {
            hits.push_back(reinterpret_cast<uintptr_t>(data + i));
        }
    }
    return hits;
}

std::optional<uintptr_t> ScanUnique(const uint8_t* data, size_t size, std::string_view pattern) {
    const auto parsed = ParseAoBPattern(pattern);
    if (!parsed) return std::nullopt;
    const auto hits = ScanSpan(data, size, *parsed);
    if (hits.size() != 1) return std::nullopt;
    return hits.front();
}

std::optional<SectionSpan> FindModuleSection(void* moduleBase, std::string_view sectionName) {
    if (!moduleBase) return std::nullopt;
    const auto* base = static_cast<const uint8_t*>(moduleBase);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return std::nullopt;

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return std::nullopt;

    const auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        char nameBuf[9]{};
        std::memcpy(nameBuf, sec->Name, 8);
        if (sectionName == nameBuf) {
            const size_t spanSize = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
            return SectionSpan{base + sec->VirtualAddress, spanSize};
        }
    }
    return std::nullopt;
}

std::optional<uintptr_t> ScanModuleSectionUnique(
    void* moduleBase,
    std::string_view sectionName,
    std::string_view pattern
) {
    const auto sec = FindModuleSection(moduleBase, sectionName);
    if (!sec) return std::nullopt;
    return ScanUnique(sec->start, sec->size, pattern);
}

std::optional<uintptr_t> FindStringInSection(
    void* moduleBase,
    std::string_view sectionName,
    std::string_view needle
) {
    if (needle.empty()) return std::nullopt;
    const auto sec = FindModuleSection(moduleBase, sectionName);
    if (!sec || sec->size < needle.size()) return std::nullopt;

    const size_t limit = sec->size - needle.size();
    for (size_t i = 0; i <= limit; ++i) {
        if (std::memcmp(sec->start + i, needle.data(), needle.size()) == 0) {
            return reinterpret_cast<uintptr_t>(sec->start + i);
        }
    }
    return std::nullopt;
}

} // namespace bw
