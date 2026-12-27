#include "common/bw_aob.h"

#include <windows.h>

#include <cstring>
#include <fstream>
#include <limits>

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

std::optional<PeFileSection> LoadPeFileSection(
    const std::filesystem::path& pePath,
    std::string_view sectionName
) {
    if (sectionName.empty() || sectionName.size() > IMAGE_SIZEOF_SHORT_NAME) {
        return std::nullopt;
    }

    std::ifstream ifs(pePath, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return std::nullopt;

    const std::streamoff endPos = ifs.tellg();
    if (endPos < static_cast<std::streamoff>(sizeof(IMAGE_DOS_HEADER))) {
        return std::nullopt;
    }
    const uint64_t fileSize = static_cast<uint64_t>(endPos);

    ifs.seekg(0, std::ios::beg);
    IMAGE_DOS_HEADER dos{};
    ifs.read(reinterpret_cast<char*>(&dos), sizeof(dos));
    if (!ifs.good() || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) {
        return std::nullopt;
    }

    const uint64_t ntOffset = static_cast<uint64_t>(dos.e_lfanew);
    constexpr uint64_t kMinNtHeaderSize =
        offsetof(IMAGE_NT_HEADERS32, OptionalHeader) + offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory);
    if (ntOffset > fileSize || kMinNtHeaderSize > fileSize - ntOffset) {
        return std::nullopt;
    }

    ifs.seekg(static_cast<std::streamoff>(ntOffset), std::ios::beg);
    IMAGE_NT_HEADERS32 nt{};
    const uint64_t ntReadSize =
        (sizeof(IMAGE_NT_HEADERS32) <= fileSize - ntOffset) ? sizeof(IMAGE_NT_HEADERS32) : kMinNtHeaderSize;
    ifs.read(reinterpret_cast<char*>(&nt), static_cast<std::streamsize>(ntReadSize));
    if (!ifs.good() || nt.Signature != IMAGE_NT_SIGNATURE) {
        return std::nullopt;
    }
    if (nt.FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        return std::nullopt;
    }
    if (nt.FileHeader.SizeOfOptionalHeader < offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory)) {
        return std::nullopt;
    }

    const uint64_t secTableOffset =
        ntOffset + offsetof(IMAGE_NT_HEADERS32, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
    const uint64_t secTableBytes =
        static_cast<uint64_t>(nt.FileHeader.NumberOfSections) * sizeof(IMAGE_SECTION_HEADER);
    if (secTableOffset > fileSize || secTableBytes > fileSize - secTableOffset) {
        return std::nullopt;
    }

    std::vector<IMAGE_SECTION_HEADER> sections(nt.FileHeader.NumberOfSections);
    if (!sections.empty()) {
        ifs.seekg(static_cast<std::streamoff>(secTableOffset), std::ios::beg);
        ifs.read(
            reinterpret_cast<char*>(sections.data()),
            static_cast<std::streamsize>(secTableBytes)
        );
        if (!ifs.good()) return std::nullopt;
    }

    for (const auto& sec : sections) {
        char nameBuf[IMAGE_SIZEOF_SHORT_NAME + 1]{};
        std::memcpy(nameBuf, sec.Name, IMAGE_SIZEOF_SHORT_NAME);
        if (sectionName != nameBuf) continue;

        uint32_t readSize = sec.SizeOfRawData;
        if (sec.Misc.VirtualSize != 0 && sec.Misc.VirtualSize < readSize) {
            readSize = sec.Misc.VirtualSize;
        }
        if (static_cast<uint64_t>(sec.PointerToRawData) > fileSize ||
            static_cast<uint64_t>(readSize) > fileSize - sec.PointerToRawData) {
            return std::nullopt;
        }

        PeFileSection out{};
        out.imageBase = nt.OptionalHeader.ImageBase;
        out.virtualAddress = sec.VirtualAddress;
        out.rawOffset = sec.PointerToRawData;
        if (readSize > 0) {
            out.bytes.resize(readSize);
            ifs.seekg(static_cast<std::streamoff>(sec.PointerToRawData), std::ios::beg);
            ifs.read(reinterpret_cast<char*>(out.bytes.data()), static_cast<std::streamsize>(readSize));
            if (!ifs.good()) return std::nullopt;
        }
        return out;
    }

    return std::nullopt;
}

std::optional<size_t> CountPeFileSectionMatches(
    const PeFileSection& section,
    std::string_view pattern
) {
    const auto parsed = ParseAoBPattern(pattern);
    if (!parsed) return std::nullopt;
    return ScanSpan(section.bytes.data(), section.bytes.size(), *parsed).size();
}

std::optional<size_t> CountPeFileSectionMatches(
    const std::filesystem::path& pePath,
    std::string_view sectionName,
    std::string_view pattern
) {
    const auto sec = LoadPeFileSection(pePath, sectionName);
    if (!sec) return std::nullopt;
    return CountPeFileSectionMatches(*sec, pattern);
}

std::optional<uint32_t> ScanPeFileSectionUnique(
    const PeFileSection& section,
    std::string_view pattern
) {
    const auto parsed = ParseAoBPattern(pattern);
    if (!parsed) return std::nullopt;
    const auto hits = ScanSpan(section.bytes.data(), section.bytes.size(), *parsed);
    if (hits.size() != 1) return std::nullopt;

    const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(section.bytes.data());
    const uint64_t offset = static_cast<uint64_t>(hits.front() - baseAddr);
    const uint64_t va =
        static_cast<uint64_t>(section.imageBase) +
        static_cast<uint64_t>(section.virtualAddress) +
        offset;
    if (va > std::numeric_limits<uint32_t>::max()) return std::nullopt;
    return static_cast<uint32_t>(va);
}

std::optional<uint32_t> ScanPeFileSectionUnique(
    const std::filesystem::path& pePath,
    std::string_view sectionName,
    std::string_view pattern
) {
    const auto sec = LoadPeFileSection(pePath, sectionName);
    if (!sec) return std::nullopt;
    return ScanPeFileSectionUnique(*sec, pattern);
}

} // namespace bw
