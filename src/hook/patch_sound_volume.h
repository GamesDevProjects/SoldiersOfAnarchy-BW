#pragma once

#include "common/bw_config.h"

#include <cstdint>

namespace bw {

inline constexpr int32_t kDsbVolumeMin = -10000;
inline constexpr int32_t kDsbVolumeMax = 0;

// Combines an individual DirectSound buffer base volume (hundredths of dB, [-10000..0])
// with the user's master SFX slider VolSound ([-10000..0]).
// Returns kDsbVolumeMin (-10000) when either input is muted (<= -10000).
int32_t CombineSoundVolumeDb(int32_t baseVolDb, int32_t masterVolDb) noexcept;

// Fixes the retail 2002 bug where COptions VolSound (channel 2) is saved by OptionsPanel
// and used for the Options preview sound, but never applied to in-game DirectSound SFX
// buffers. Hooks CSoundBuffer lifecycle/SetVolume and COptions::SetVolume (RU == EN).
bool InstallSoundVolumePatch(const Config& cfg);
void UninstallSoundVolumePatch();

} // namespace bw
