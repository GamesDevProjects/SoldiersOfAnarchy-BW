#pragma once

#include <array>
#include <cstdint>

namespace bw::sig {

struct SignatureSpec {
    const char* name;
    const char* section;
    const char* pattern;
};

// Verified 1:1 RU + EN v1.1.2.178 AoB signatures (4-byte addresses/rel32 wildcarded).

inline constexpr SignatureSpec kTraceFileCreateCall{
    "TRACEFILE_CREATE_CALL",
    ".text",
    "6A 00 68 80 00 00 00 6A 02 6A 00 6A 00 68 00 00 00 40 50 FF 15 ?? ?? ?? ?? 89 45 04"
};

inline constexpr SignatureSpec kWindowSetup{
    "WINDOW_SETUP",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 50 53 55 56 8B E9 57"
};

inline constexpr SignatureSpec kCreateWindowSite{
    "CREATE_WINDOW_SITE",
    ".text",
    "50 52 33 D2 66 8B 55 7C 52 51 FF 15 ?? ?? ?? ?? 8B F8 3B FB 75 1C"
};
inline constexpr uintptr_t kCreateWindowCallOffset = 0x0A;
inline constexpr uintptr_t kCreateWindowReturnOffset = 0x10;

inline constexpr SignatureSpec kMessageHandlerMinimize1{
    "MESSAGE_HANDLER_MINIMIZE_1",
    ".text",
    "83 EC 20 53 55 8B 6C 24 30 56 83 FD 08 57 8B F1 75 0D 8B 44 24 34 6A 06 50 FF 15 ?? ?? ?? ??"
};
inline constexpr uintptr_t kMessageHandlerMinimize1CallOffset = 0x19;
inline constexpr uintptr_t kMessageHandlerMinimize1ReturnOffset = 0x1F;

inline constexpr SignatureSpec kMinimize2{
    "MINIMIZE_2",
    ".text",
    "8B 44 24 34 6A 06 50 FF 15 ?? ?? ?? ?? E9 ?? ?? ?? ??"
};
inline constexpr uintptr_t kMinimize2CallOffset = 0x07;
inline constexpr uintptr_t kMinimize2ReturnOffset = 0x0D;

inline constexpr SignatureSpec kWmActivateAppStyle{
    "WM_ACTIVATEAPP_STYLE",
    ".text",
    "0D 00 00 08 00 50 6A F0 52 FF 15 ?? ?? ?? ?? 38 9E C5 00 00 00"
};
inline constexpr uintptr_t kWmActivateAppStyleCallOffset = 0x09;
inline constexpr uintptr_t kWmActivateAppStyleReturnOffset = 0x0F;

inline constexpr SignatureSpec kRenderFrame{
    "RENDER_FRAME",
    ".text",
    "56 57 8B F9 8B 07 FF 50 34 8B F0 85 F6 0F 8C ?? ?? ?? ?? 8B 47 0C 6A 00"
};

inline constexpr SignatureSpec kSurfaceBusyCheck{
    "SURFACE_BUSY_CHECK",
    ".text",
    "81 FE AE 01 76 88 75 07 5F 33 C0 5E C2 04 00 85 F6 7D 3D F6 05 ?? ?? ?? ?? 01"
};

inline constexpr SignatureSpec kOptionGetter{
    "OPTION_GETTER",
    ".text",
    "8B 44 24 04 8D 04 80 8B 04 C5 ?? ?? ?? ?? C2 04 00"
};

inline constexpr SignatureSpec kIntroCheck{
    "INTRO_CHECK",
    ".text",
    "6A 09 8B CE E8 ?? ?? ?? ?? 83 F8 01 0F 85 ?? ?? ?? ?? 6A 1C"
};
inline constexpr uintptr_t kIntroCheckCallOffset = 0x04;
inline constexpr uintptr_t kIntroCheckReturnOffset = 0x09;

inline constexpr SignatureSpec kArchiveOpen{
    "ARCHIVE_OPEN",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 81 EC 54 01 00 00 53 55 56 8B B4 24 70 01 00 00 8B E9 57"
};

inline constexpr SignatureSpec kSoundLookupCall{
    "SOUND_LOOKUP_CALL",
    ".text",
    "8B 4E 30 6A 00 50 E8 ?? ?? ?? ?? 8B E8 8B 44 24 10 85 ED 0F 95 C3 40"
};
inline constexpr uintptr_t kSoundLookupCallOffset = 0x06;
inline constexpr uintptr_t kSoundLookupReturnOffset = 0x0B;

inline constexpr std::array<SignatureSpec, 12> kAllSignatures{{
    kTraceFileCreateCall,
    kWindowSetup,
    kCreateWindowSite,
    kMessageHandlerMinimize1,
    kMinimize2,
    kWmActivateAppStyle,
    kRenderFrame,
    kSurfaceBusyCheck,
    kOptionGetter,
    kIntroCheck,
    kArchiveOpen,
    kSoundLookupCall,
}};

} // namespace bw::sig
