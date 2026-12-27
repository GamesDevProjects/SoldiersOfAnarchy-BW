#include "hook/bw_build_info.h"

#include "common/bw_aob.h"

#include <windows.h>

namespace bw {

const char* BuildName(GameBuild build) {
    switch (build) {
        case GameBuild::Retail_112178_RU: return "v1.1.2.178 RU (Russobit-M)";
        case GameBuild::Retail_112178_EN: return "v1.1.2.178 EN";
        case GameBuild::Unknown:          return "Unknown";
    }
    return "Unknown";
}

GameBuild ClassifyBuild(uint32_t entryPointRva, bool hasSimonSchusterLogoString) {
    if (entryPointRva == 0x0035CEBCu && !hasSimonSchusterLogoString) {
        return GameBuild::Retail_112178_RU;
    }
    if (entryPointRva == 0x0035CEFCu && hasSimonSchusterLogoString) {
        return GameBuild::Retail_112178_EN;
    }
    return GameBuild::Unknown;
}

BuildInfo DetectCurrentBuild() {
    BuildInfo info{};
    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return info;

    info.imageBase = reinterpret_cast<uintptr_t>(exe);
    const auto* base = reinterpret_cast<const uint8_t*>(exe);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return info;

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return info;

    info.entryPointRva = nt->OptionalHeader.AddressOfEntryPoint;
    info.timeDateStamp = nt->FileHeader.TimeDateStamp;
    info.imageSize = nt->OptionalHeader.SizeOfImage;
    info.hasSimonSchusterLogoString =
        FindStringInSection(exe, ".data", "s_s_logo.bik").has_value();

    info.build = ClassifyBuild(info.entryPointRva, info.hasSimonSchusterLogoString);
    return info;
}

} // namespace bw
