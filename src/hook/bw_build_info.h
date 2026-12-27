#pragma once

#include <cstdint>

namespace bw {

enum class GameBuild {
    Unknown = 0,
    Retail_112178_RU, // Russian Russobit-M v1.1.2.178 (no s_s_logo.bik in startup playlist)
    Retail_112178_EN, // English v1.1.2.178 (includes s_s_logo.bik in startup playlist)
};

struct BuildInfo {
    GameBuild build = GameBuild::Unknown;
    uintptr_t imageBase = 0;
    uint32_t entryPointRva = 0;
    uint32_t timeDateStamp = 0;
    uint32_t imageSize = 0;
    bool hasSimonSchusterLogoString = false;
};

const char* BuildName(GameBuild build);

// Classifies a build from PE metadata and string probe (exposed for unit tests).
GameBuild ClassifyBuild(uint32_t entryPointRva, bool hasSimonSchusterLogoString);

// Inspects the currently loaded host executable (GetModuleHandleW(nullptr)).
BuildInfo DetectCurrentBuild();

} // namespace bw
