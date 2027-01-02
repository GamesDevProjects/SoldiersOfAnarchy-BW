#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>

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

inline constexpr SignatureSpec kWmSizeStyle{
    "WM_SIZE_STYLE",
    ".text",
    "0D 00 00 08 00 50 8B 46 78 6A F0 50 FF 15 ?? ?? ?? ?? E9 ?? ?? ?? ??"
};
inline constexpr uintptr_t kWmSizeStyleCallOffset = 0x0C;
inline constexpr uintptr_t kWmSizeStyleReturnOffset = 0x12;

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

// Stage 1 Slice 2 (REQ-8 Camera QoL & shared mission lifecycle tracking)

inline constexpr SignatureSpec kCamTick{
    "CAM_TICK",
    ".text",
    "A0 ?? ?? ?? ?? 81 EC C0 00 00 00 A8 20 53 55 56 57 8B E9 74"
};

inline constexpr SignatureSpec kCamWheelRay{
    "CAM_WHEEL_RAY",
    ".text",
    "83 EC ?? 8D 41 18 56 8B D0 D9 41 24 8B 32 89 74"
};

inline constexpr SignatureSpec kCamContinuousRay{
    "CAM_CONTINUOUS_RAY",
    ".text",
    "83 EC ?? 8B 44 24 1C 8B C8 8B 11 89 54 24 0C 8B 51 04 89 54 24 10 8B 49 08 89 4C 24 14 8B 4C"
};

inline constexpr SignatureSpec kCamIntegrate{
    "CAM_INTEGRATE",
    ".text",
    "83 EC 08 53 55 8B 6C 24 20 56 57 8B F1 55 32 DB E8 ?? ?? ?? ??"
};

inline constexpr SignatureSpec kMissionInputAllowed{
    "MISSION_INPUT_ALLOWED",
    ".text",
    "56 8B F1 E8 ?? ?? ?? ?? 84 C0 75 14 8B 86 68 02 00 00 8A 48 58"
};

inline constexpr SignatureSpec kUiModalQuery{
    "UI_MODAL_QUERY",
    ".text",
    "8B 91 74 01 00 00 85 D2 75 ?? 33 C0 33 C9 3B C8 1B C0 F7 D8 C3"
};

inline constexpr SignatureSpec kMissionTick{
    "MISSION_TICK",
    ".text",
    "A0 ?? ?? ?? ?? 83 EC 08 A8 20 56 8B F1 74 33 68 B0 D5 85 00"
};

inline constexpr SignatureSpec kMissionCleanup{
    "MISSION_CLEANUP",
    ".text",
    "56 8B F1 8B 8E 70 02 00 00 E8 ?? ?? ?? ?? 8B 8E 44 02 00 00"
};

inline constexpr SignatureSpec kMissionDestructor{
    "MISSION_DESTRUCTOR",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 08 53 56 8B F1 89 74 24 0C C7 06 68 05 7D 00"
};

// Stage 1 Slice 2 (REQ-9 Single-Player Tactical Active Pause)

inline constexpr SignatureSpec kPauseSpCallBlock{
    "PAUSE_SP_CALL_BLOCK",
    ".text",
    "6A 00 6A 00 6A 0D 8B CE E8 ?? ?? ?? ?? 81 3F 08 04 00 00"
};
inline constexpr uintptr_t kPauseSpCallOffset = 0x08;
inline constexpr uintptr_t kPauseSpReturnOffset = 0x0D;

inline constexpr SignatureSpec kPauseSpMpBranch{
    "PAUSE_SP_MP_BRANCH",
    ".text",
    "81 3F 19 04 00 00 75 25 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 74 09 8B CE E8 ?? ?? ?? ?? EB 0D 6A 00 6A 00 6A 0D 8B CE E8 ?? ?? ?? ??"
};
inline constexpr uintptr_t kPauseSpMpNetworkMovOffset = 0x08;
inline constexpr uintptr_t kPauseSpMpNetworkGlobalOffset = 0x0A;
inline constexpr uintptr_t kPauseSpMpIsMultiplayerCallOffset = 0x0E;
inline constexpr uintptr_t kPauseSpMpIsMultiplayerNextOffset = 0x13;
inline constexpr uintptr_t kPauseSpMpSpBlockOffset = 0x20;

inline constexpr SignatureSpec kMissionCommandForward{
    "MISSION_COMMAND_FORWARD",
    ".text",
    "8B 44 24 0C 8B 54 24 08 8B 89 1C 02 00 00 50 8B 44 24 08 52 ??"
};

inline constexpr SignatureSpec kMissionTimerPartialPause{
    "MISSION_TIMER_PARTIAL_PAUSE",
    ".text",
    "8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 75 23 8B 86 1C 01 00 00 2B C7"
};
inline constexpr uintptr_t kMissionTimerPartialPauseCallOffset = 0x06;
inline constexpr uintptr_t kMissionTimerPartialPauseReturnOffset = 0x0B;

inline constexpr SignatureSpec kKiMissionTick{
    "KI_MISSION_TICK",
    ".text",
    "A0 ?? ?? ?? ?? 56 A8 20 57 8B F1 74 33 68 BC B3 85 00"
};

inline constexpr SignatureSpec kLandscapeTick{
    "LANDSCAPE_TICK",
    ".text",
    "A0 ?? ?? ?? ?? 56 A8 20 8B F1 74 33 68 44 38 86 00"
};

inline constexpr SignatureSpec kWeatherTick{
    "WEATHER_TICK",
    ".text",
    "A0 ?? ?? ?? ?? 56 A8 20 8B F1 74 33 68 70 F6 85 00"
};

inline constexpr SignatureSpec kGlobalEffectsTick{
    "GLOBAL_EFFECTS_TICK",
    ".text",
    "A0 ?? ?? ?? ?? 53 55 56 A8 20 8B D9 74 30 68 EC 54 86 00"
};

inline constexpr SignatureSpec kMissionStartFinal{
    "MISSION_START_FINAL",
    ".text",
    "64 A1 00 00 00 00 6A FF 68 ?? ?? ?? ?? 50 A1 ?? ?? ?? ?? 64 89 25 00 00 00 00 81 EC F4 05 00 00 A9 00 00 00 01 56 8B F1 74 33 68 CC D8 85 00"
};

// Stage 1 Slice 3A (REQ-10a Widescreen DesignSpace, Picking, Cursor, Fonts & Pillarbox Clear)

// Four return addresses inside HandleMessage (kMessageHandlerMinimize1, 0x628520)
// immediately following E8 calls to EventDispatcher (0x629870).
inline constexpr std::array<uintptr_t, 4> kHandleMessageEventDispatchReturnOffsets{{
    0x35Cu, // mouse motion X (type 5, axis 0x80000000)
    0x489u, // wheel dispatch 1 (type 7)
    0x4D8u, // wheel dispatch 2 (type 6, shared stack buffer)
    0x94Eu, // mouse motion Y / buttons (type 5/6/7/8)
}};

inline constexpr SignatureSpec kEventDispatcher{
    "EVENT_DISPATCHER",
    ".text",
    "56 8B F1 57 8D BE 9C 00 00 00 57 FF 15 ?? ?? ?? ?? 8B 4C 24 10"
};

inline constexpr SignatureSpec kSetCursorAxis{
    "SET_CURSOR_AXIS",
    ".text",
    "8B 44 24 04 83 EC 10 53 56 57 33 DB 33 FF 3D 00 00 00 80 8B F1 0F 84 ?? ?? ?? ??"
};

inline constexpr SignatureSpec kUiRectTransform{
    "UI_RECT_TRANSFORM",
    ".text",
    "83 EC 28 53 55 56 8B 35 ?? ?? ?? ?? 33 DB 8B E9"
};

inline constexpr SignatureSpec kDxuiCursors{
    "DXUI_CURSORS",
    ".text",
    "83 EC 2C 53 8B D9 8B 43 08 85 C0 7F ?? 33 C0 5B"
};

inline constexpr SignatureSpec kUiCaption{
    "UI_CAPTION",
    ".text",
    "83 EC 30 53 8B D9 8B 4C 24 ?? 8B C1 8B 10 89 54 24 24"
};

inline constexpr SignatureSpec kUiControl{
    "UI_CONTROL",
    ".text",
    "A1 ?? ?? ?? ?? 81 EC 94 00 00 00 8B 80 14 01 00 00"
};

inline constexpr SignatureSpec kUiPanel{
    "UI_PANEL",
    ".text",
    "81 EC ?? ?? ?? ?? 53 55 56 33 DB 33 F6 33 ED 57 8B F9"
};

inline constexpr SignatureSpec kBinkPlayer{
    "BINK_PLAYER",
    ".text",
    "81 EC D8 00 00 00 56 8B F1 8B 46 14 85 C0 75 ??"
};

inline constexpr SignatureSpec kSelectorUi{
    "SELECTOR_UI",
    ".text",
    "81 EC 08 01 00 00 8B 15 ?? ?? ?? ?? 8B C1 53 33 DB"
};

inline constexpr SignatureSpec kMinimapA{
    "MINIMAP_A",
    ".text",
    "55 8B EC 83 E4 F8 81 EC ?? ?? ?? ?? 53 55 56 8B F1 33 ED 57 39 AE 9C 00 00 00"
};

inline constexpr SignatureSpec kMinimapB{
    "MINIMAP_B",
    ".text",
    "A0 ?? ?? ?? ?? 83 EC 34 A8 20 53 57 8B D9"
};

inline constexpr SignatureSpec kMinimapC{
    "MINIMAP_C",
    ".text",
    "83 EC 08 A1 ?? ?? ?? ?? 53 BB 00 00 70 C2 55"
};

inline constexpr SignatureSpec kMinimapD{
    "MINIMAP_D",
    ".text",
    "83 EC 38 53 55 56 8B F1 8B 0D ?? ?? ?? ?? 33 DB"
};

inline constexpr SignatureSpec kMinimapE{
    "MINIMAP_E",
    ".text",
    "83 EC 1C D9 44 24 28 D8 05 ?? ?? ?? ?? 8B 44 24 20"
};

inline constexpr SignatureSpec kCamEvent{
    "CAM_EVENT",
    ".text",
    "83 EC 14 53 55 56 8B F1 33 DB 57 8A 86 D4 00 00 00 84 C0 0F 85 ?? ?? ?? ??"
};

inline constexpr SignatureSpec kUiPopupClamp{
    "UI_POPUP_CLAMP",
    ".text",
    "8B 44 24 0C 8B 4C 24 04 D9 40 6C D9 C0 D8 01 8B 40 70 89 44 24 0C D8 05 ?? ?? ?? ??"
};

inline constexpr SignatureSpec kPickR1Anchor{
    "PICK_R1_ANCHOR",
    ".text",
    "7C ?? 8B 4D 40 8D 94 24 A4 00 00 00 57 52 E8 2D 13 FE FF"
};
inline constexpr int32_t kPickR1EntryDelta = -0x3D0;

inline constexpr SignatureSpec kPickR2Anchor{
    "PICK_R2_ANCHOR",
    ".text",
    "7C ?? 8B 4D 40 8D 94 24 A4 00 00 00 57 52 E8 3D 0F FE FF"
};
inline constexpr int32_t kPickR2EntryDelta = -0x3D0;

inline constexpr SignatureSpec kPickR3Anchor{
    "PICK_R3_ANCHOR",
    ".text",
    "7C ?? 8B 4E 40 8D 54 24 70 53 52 E8 ?? ?? ?? ?? 8B E8 89 6C 24 20"
};
inline constexpr int32_t kPickR3EntryDelta = -0x3F1;

inline constexpr SignatureSpec kPickR4Anchor{
    "PICK_R4_ANCHOR",
    ".text",
    "7C ?? 8B 4D 40 8D 94 24 A4 00 00 00 57 52 E8 7D 06 FE FF"
};
inline constexpr int32_t kPickR4EntryDelta = -0x3D0;

inline constexpr SignatureSpec kSelectionBoxHit{
    "SELECTION_BOX_HIT",
    ".text",
    "83 EC 7C 56 8B F1 8B 8C 24 ?? ?? ?? ?? 8D 54 24 20 52 8B 01 FF 50 48"
};

inline constexpr SignatureSpec kObjectUiProject{
    "OBJECT_UI_PROJECT",
    ".text",
    "83 EC 20 56 8B F1 8B 8E 6C 02 00 00 85 C9 0F 84 ?? ?? ?? ??"
};

inline constexpr SignatureSpec kInitializeFonts{
    "INITIALIZE_FONTS",
    ".text",
    "83 EC 14 53 55 56 57 8B F9 E8 ?? ?? ?? ?? 50 FF 15 ?? ?? ?? ??"
};
inline constexpr uintptr_t kInitializeFontsCreateFontMovOffset = 0x181u;
inline constexpr uintptr_t kInitializeFontsCreateFontDispOffset = 0x183u;

inline constexpr SignatureSpec kRenderClearCall{
    "RENDER_CLEAR_CALL",
    ".text",
    "6A 00 68 00 00 80 3F 6A 00 8B 08 8D 97 ?? ?? ?? ?? 6A 02 52 6A 01 50 FF 51 28"
};
inline constexpr uintptr_t kRenderClearPushOpcodeOffset = 0x11u;
inline constexpr uintptr_t kRenderClearFlagsByteOffset = 0x12u;

// Font glyph X-origin unit-mismatch fix (CDXFont::FormatLine 0x00631ED5, 31 bytes, RU & EN).
inline constexpr SignatureSpec kFontGlyphXOrigin{
    "FONT_GLYPH_X_ORIGIN",
    ".text",
    "DB 43 10 83 EC 08 D8 84 24 88 00 00 00 D8 76 74 DD 1C 24 E8 ?? ?? ?? ?? D8 4E 74 D9 5C 24 38"
};

// Cutscene bottom letterbox bar (MovieStripeIn/Out 0x004E330B/0x004E339A) & UIObject::StartSlideAnim (0x0069AC90).
inline constexpr SignatureSpec kMovieStripeInBottom{
    "MOVIE_STRIPE_IN_BOTTOM",
    ".text",
    "A1 ?? ?? ?? ?? 8B 88 84 02 00 00 8B 80 80 02 00 00 51 D9 40 70 8B 11 D8 2D 54 69 7C 00 D9 1C 24 6A 00 FF 52 0C"
};

inline constexpr SignatureSpec kMovieStripeOutBottom{
    "MOVIE_STRIPE_OUT_BOTTOM",
    ".text",
    "8B 0D ?? ?? ?? ?? 68 00 00 16 44 6A 00 8B 89 84 02 00 00 8B 11 FF 52 0C"
};
inline constexpr uintptr_t kMovieStripeOutBottomCallOffset = 0x15u;
inline constexpr uintptr_t kMovieStripeOutBottomReturnOffset = 0x18u;

inline constexpr SignatureSpec kUiStartSlideAnim{
    "UI_START_SLIDE_ANIM",
    ".text",
    "83 EC 08 56 8B F1 8B 06 FF 50 4C 84 C0 0F 85 DD 00 00 00 8B 46 60 8B 4C 24 14 8B 56 5C 89 46 14"
};

// Stage 1 Slice 3B Parts 1 & 2 (REQ-10b 4:3 Menu Centering, Root Clipping, Overlays & Drag-and-Drop)

inline constexpr SignatureSpec kContainerInit{
    "CONTAINER_INIT",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 51 53 55 56 8B F1 83 CD FF 39 AE 50 01 00 00"
};

inline constexpr SignatureSpec kRootRender{
    "ROOT_RENDER",
    ".text",
    "83 EC 10 57 8B F9 8B 4C 24 ?? 8B C1 8B 10 89 54 24 04 D9 44 24 04 D8 47 5C"
};

inline constexpr SignatureSpec kHardcodedRootClip{
    "HARDCODED_ROOT_CLIP",
    ".text",
    "C7 44 24 0C 00 00 00 00 C7 44 24 14 00 00 48 44 C7 44 24 10 00 00 00 00 C7 44 24 18 00 00 16 44 ?? ?? 8B 4F 10 8D 44 24 0C 50 8B 11 FF 52 78"
};
inline constexpr uintptr_t kHardcodedRootClipCallOffset = 0x2Cu;
inline constexpr uintptr_t kHardcodedRootClipReturnOffset = 0x2Fu;

inline constexpr SignatureSpec kUiSetPos{
    "UI_SET_POS",
    ".text",
    "D9 44 24 ?? 56 8B F1 51 D8 66 60 8B 06 D9 1C 24 D9 44 24 0C D8 66 5C"
};

inline constexpr SignatureSpec kUiSetSize{
    "UI_SET_SIZE",
    ".text",
    "8B 44 24 ?? 56 8B F1 8B 4C 24 0C 89 46 6C 8A 86 F6 00 00 00 84 C0 89 4E 70"
};

inline constexpr SignatureSpec kMissionOverlay264{
    "MISSION_OVERLAY_264",
    ".text",
    "68 00 00 16 44 68 00 00 48 44 8B ?? FF 50 10 8B 8E 64 02 00 00"
};
inline constexpr uintptr_t kMissionOverlay264CallOffset = 0x0Cu;
inline constexpr uintptr_t kMissionOverlay264ReturnOffset = 0x0Fu;

inline constexpr SignatureSpec kMissionOverlay268{
    "MISSION_OVERLAY_268",
    ".text",
    "68 00 00 16 44 68 00 00 48 44 8B ?? FF 50 10 8B 8E 68 02 00 00"
};
inline constexpr uintptr_t kMissionOverlay268CallOffset = 0x0Cu;
inline constexpr uintptr_t kMissionOverlay268ReturnOffset = 0x0Fu;

inline constexpr SignatureSpec kDragLayerSize{
    "DRAG_LAYER_SIZE",
    ".text",
    "68 00 00 16 44 68 00 00 48 44 8B ?? FF 52 10 8B 8E 40 01 00 00"
};
inline constexpr uintptr_t kDragLayerSizeCallOffset = 0x0Cu;
inline constexpr uintptr_t kDragLayerSizeReturnOffset = 0x0Fu;

inline constexpr SignatureSpec kDragInitSetPos{
    "DRAG_INIT_SETPOS",
    ".text",
    "D9 44 24 10 8B 8E 1C 01 00 00 D8 A6 2C 01 00 00 51 8B 11 D9 1C 24 D9 44 24 ?? D8 A6 28 01 00 00 51 D9 1C 24 FF 52 0C"
};
inline constexpr uintptr_t kDragInitSetPosCallOffset = 0x24u;
inline constexpr uintptr_t kDragInitSetPosReturnOffset = 0x27u;

inline constexpr SignatureSpec kDragMoveSetPos{
    "DRAG_MOVE_SETPOS",
    ".text",
    "D9 44 24 18 8B 8E 1C 01 00 00 D8 A6 2C 01 00 00 51 8B 11 D9 1C 24 D9 44 24 ?? D8 A6 28 01 00 00 51 D9 1C 24 FF 52 0C"
};
inline constexpr uintptr_t kDragMoveSetPosCallOffset = 0x24u;
inline constexpr uintptr_t kDragMoveSetPosReturnOffset = 0x27u;

// Stage 1 Slice 3B Part 3 (REQ-10c LAY_MISSION_MAIN.lay In-Memory Runtime Reflow)

inline constexpr SignatureSpec kMissionLayoutLoadCall{
    "MISSION_LAYOUT_LOAD_CALL",
    ".text",
    "57 8D 8D 00 01 00 00 E8 ?? ?? ?? ?? 8B F0 85 FF 74 ?? 8B 07 6A 01"
};
inline constexpr uintptr_t kMissionLayoutLoadCallOffset = 0x07u;
inline constexpr uintptr_t kMissionLayoutLoadReturnOffset = 0x0Cu;

// Stage 2 Slice 3 (REQ-8 / REQ-10 Render-Pass Bridge & Stock Shadow RTT)

inline constexpr SignatureSpec kMissionRender{
    "MISSION_RENDER",
    ".text",
    "51 56 57 8B F9 8B 87 50 02 00 00 8A 48 10 84 C9"
};

inline constexpr SignatureSpec kBunkerRender{
    "BUNKER_RENDER",
    ".text",
    "56 57 8B F9 8B 47 24 83 F8 04 74 77 83 F8 02 74 72"
};

inline constexpr SignatureSpec kStartRender{
    "START_RENDER",
    ".text",
    "56 57 8B F9 8B 4F 2C E8 ?? ?? ?? ?? 8B F0 85 F6"
};
inline constexpr uintptr_t kStartRenderSkyCallOffset = 0x07u;
inline constexpr uintptr_t kStartRenderSkyReturnOffset = 0x0Cu;

// Stage 1 Polish (S1-12): post-prologue CY2KStart::Render -> CStartSky::Render call site
// (kStartRender + 0x07). Starts past the 7-byte prologue so it remains uniquely scannable
// even after patch_render_pass installs a MinHook prologue detour at kStartRender.
inline constexpr SignatureSpec kStartSkyCallSite{
    "START_SKY_CALL_SITE",
    ".text",
    "E8 ?? ?? ?? ?? 8B F0 85 F6 7C 0E 8B 4F 38 8B 01 FF 50 14 8B F0 85 F6 7D 3D"
};

inline constexpr SignatureSpec kLandscapeRender{
    "LANDSCAPE_RENDER",
    ".text",
    "83 EC 44 A1 ?? ?? ?? ?? 56 57 8D 54 24 0C 8B F9"
};

inline constexpr SignatureSpec kStockShadowRttGen{
    "STOCK_SHADOW_RTT_GEN",
    ".text",
    "83 EC 60 57 8B F9 8B 47 0C 85 C0 75 07 33 C0 5F 83 C4 60 C3"
};

// Stage 3 (Pathfinding & Squad Movement: CRouter, FootprintCost, UnitPath, CharMove, VehMove)

inline constexpr SignatureSpec kCRouterTick{
    "CROUTER_TICK",
    ".text",
    "A0 88 12 86 00 56 A8 20 57 8B F1 74 33 68 E4 2D"
};

inline constexpr SignatureSpec kCRouterStartJob{
    "CROUTER_START_JOB",
    ".text",
    "56 8B F1 8B 8E A0 00 00 00 85 C9 74 10 8B 01 6A"
};

inline constexpr SignatureSpec kCRouterStep{
    "CROUTER_STEP",
    ".text",
    "81 EC B4 00 00 00 53 55 56 8B F1 33 DB 57 38 9E"
};

inline constexpr SignatureSpec kCRouterBeginSearch{
    "CROUTER_BEGIN_SEARCH",
    ".text",
    "8A 44 24 08 53 33 DB 56 3A C3 8B F1 74 16 8B 96"
};

inline constexpr SignatureSpec kCRouterSearchSlice{
    "CROUTER_SEARCH_SLICE",
    ".text",
    "83 EC 08 53 55 56 8B F1 33 DB 57 8B 86 A0 00 00"
};

inline constexpr SignatureSpec kCRouterMoveCost{
    "CROUTER_MOVE_COST",
    ".text",
    "51 53 55 56 8B 74 24 1C 8B E9 57 8B 7C 24 24 8B"
};

inline constexpr SignatureSpec kCRouterBuildWaypoints{
    "CROUTER_BUILD_WAYPOINTS",
    ".text",
    "83 EC 24 55 8B E9 57 89 6C 24 08 8B 45 6C 85 C0"
};

inline constexpr SignatureSpec kCRouterDeliverPath{
    "CROUTER_DELIVER_PATH",
    ".text",
    "83 EC 08 53 8B 99 A0 00 00 00 55 89 4C 24 0C 8B"
};

inline constexpr SignatureSpec kFootprintCost{
    "FOOTPRINT_COST",
    ".text",
    "83 EC 4C 53 55 8B E9 56 57 C7 44 24 10 00 00 80"
};

inline constexpr SignatureSpec kUnitPathCalcSmoothPath{
    "UNIT_PATH_CALC_SMOOTH_PATH",
    ".text",
    "55 8B EC 83 E4 F8 83 EC 64 53 56 8B F1 57"
};

inline constexpr SignatureSpec kCharMoveTick{
    "CHAR_MOVE_TICK",
    ".text",
    "A0 88 12 86 00 81 EC AC 00 00 00 A8 20 53 55 56 57 8B F1"
};

inline constexpr SignatureSpec kCharMoveTryNextSeg{
    "CHAR_MOVE_TRY_NEXT_SEG",
    ".text",
    "83 EC 0C 57 8B F9 C6 44 24 07 00"
};

inline constexpr SignatureSpec kVehMoveTick{
    "VEH_MOVE_TICK",
    ".text",
    "A0 88 12 86 00 83 EC 18 A8 20 53 55 56 57 8B F1"
};

inline constexpr SignatureSpec kVehMoveMovement{
    "VEH_MOVE_MOVEMENT",
    ".text",
    "64 A1 00 00 00 00 6A FF 68 ?? ?? 7B 00 50 64 89 25 00 00 00 00 81 EC 2C 01 00 00"
};

inline constexpr SignatureSpec kVehMoveAdvance{
    "VEH_MOVE_ADVANCE",
    ".text",
    "83 EC 10 53 55 56 57 8B F1 E8 ?? D1 F6 FF 33 DB 3B C3 74 05 8D 78 EC EB 02 33 FF"
};

inline constexpr SignatureSpec kVehMoveWait{
    "VEH_MOVE_WAIT",
    ".text",
    "53 55 56 57 8B F1 E8 ?? B3 F6 FF 33 ED 3B C5 74 05 8D 58 EC EB 02 33 DB 8B BE"
};

inline constexpr SignatureSpec kVehMoveInitSeg{
    "VEH_MOVE_INIT_SEG",
    ".text",
    "83 EC 08 53 56 57 8B F1 E8 ?? AD F6 FF 33 DB 3B C3"
};

// Stage 4 Slice 1 (WorldGeometryEnd / WorldEnd render-pass boundaries & clean function detours)

inline constexpr SignatureSpec kMissionWorldGeometryEnd{
    "MISSION_WORLD_GEOMETRY_END",
    ".text",
    "FF 50 1C 8B F0 8A 47 3A 84 C0 75 11 85 F6 7C 7C 8B"
};

inline constexpr SignatureSpec kMissionWorldEnd{
    "MISSION_WORLD_END",
    ".text",
    "8A 47 38 84 C0 74 0D 8B 8F 6C 02 00 00 8B 11 FF"
};

inline constexpr SignatureSpec kBunkerWorldGeometryEnd{
    "BUNKER_WORLD_GEOMETRY_END",
    ".text",
    "FF 50 1C 8B F0 85 F6 7C 11 8B 8F F0 05 00 00 8B 11"
};

inline constexpr SignatureSpec kBunkerWorldEnd{
    "BUNKER_WORLD_END",
    ".text",
    "8B 8F F0 05 00 00 8B 11 FF 52 14 8B F0 85 F6 7D"
};

inline constexpr SignatureSpec kLandscapeRenderPass2{
    "LANDSCAPE_RENDER_PASS2",
    ".text",
    "A1 ?? ?? ?? ?? 56 8B F1 6A 01 8B 08 6A 1C 50 FF 51 50 A1 ?? ?? ?? ?? 6A 01 68 8F 00 00 00"
};

inline constexpr SignatureSpec kGuiRender{
    "GUI_RENDER",
    ".text",
    "A1 ?? ?? ?? ?? 83 EC 10 8B 80 14 01 00 00 53 56 57 8B 40 08 8B F9 8B 48 1C"
};

inline constexpr SignatureSpec kMissionSelectorRender{
    "MISSION_SELECTOR_RENDER",
    ".text",
    "56 8B F1 8B 8E B4 00 00 00 E8 ?? ?? ?? ?? 84 C0 74 0D 8B 8E B4 00 00 00 E8 ?? ?? ?? ?? 5E C3"
};

// Stage 4 Slice 1 Task 2 (Dynamic Light FX Harvesters: ID27, ID29, ParticleWrapper, FireShape01, Ex01, WeaponFlash)

inline constexpr SignatureSpec kFxLight27Render{
    "FX_LIGHT27_RENDER",
    ".text",
    "81 EC F0 00 00 00 56 8B F1 57 8B 46 2C 8B 4E 28"
};

inline constexpr SignatureSpec kFxLight27Load{
    "FX_LIGHT27_LOAD",
    ".text",
    "81 EC 0C 01 00 00 53 8B 9C 24 14 01 00 00 56 57 8B F1 53 E8 ?? ?? ?? ??"
};

inline constexpr SignatureSpec kFxLight29Render{
    "FX_LIGHT29_RENDER",
    ".text",
    "81 EC D0 00 00 00 56 8B F1 8B 46 2C 8B 4E 28 3B"
};

inline constexpr SignatureSpec kFxParticleWrapperRender{
    "FX_PARTICLE_WRAPPER_RENDER",
    ".text",
    "83 EC 44 53 56 57 8B F9 8B 47 2C 8B 4F 28 3B C8"
};

inline constexpr SignatureSpec kFxParticleRenderCallSite{
    "FX_PARTICLE_RENDER_CALLSITE",
    ".text",
    "8D 4F 48 E8 ?? ?? ?? ?? 8B F0 A1 ?? ?? ?? ?? 53 6A 0E"
};

inline constexpr SignatureSpec kFxFireShape01Render{
    "FX_FIRESHAPE01_RENDER",
    ".text",
    "81 EC 90 00 00 00 53 56 8B F1 57 8B 46 2C 8B 4E"
};

inline constexpr SignatureSpec kFxEx01Render{
    "FX_EX01_RENDER",
    ".text",
    "83 EC 40 53 56 57 8B F9 8B 47 2C 8B 4F 28 3B C8 74 0E 8B 17 50 8B CF FF 52 64 8B 47 2C 89 47 28 A1"
};

inline constexpr SignatureSpec kWeaponFlashToggle{
    "WEAPON_FLASH_TOGGLE",
    ".text",
    "56 8B F1 57 8B 86 E8 00 00 00 85 C0 0F 84 C0 00"
};

// Stage 4 Slice 2 Task 1 (Universal CEdit Text-Focus Guard & Modern Controls)

inline constexpr SignatureSpec kEditFocusGain{
    "EDIT_FOCUS_GAIN",
    ".text",
    "56 8B F1 6A 01 8B 4E 40 8B 56 44 C7 86 80 02 00 00 00 00 00 00"
};

inline constexpr SignatureSpec kEditFocusLoss{
    "EDIT_FOCUS_LOSS",
    ".text",
    "56 8B F1 6A 02 8B 4E 40 8B 56 44 C7 86 80 02 00 00 01 00 00 00"
};

inline constexpr SignatureSpec kEditDestructor{
    "EDIT_DESTRUCTOR",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 51 53 56 8B F1 89 74 24 08 C7 06 ?? ?? ?? ?? 8A 86 8C 02 00 00"
};

inline constexpr SignatureSpec kKeymapGetDefaults{
    "KEYMAP_GET_DEFAULTS",
    ".text",
    "B8 ?? ?? ?? ?? C3 90 90 90 90 90 90 90 90 90 90 B8 43 00 00 00 C3"
};
inline constexpr uintptr_t kKeymapGetDefaultsTableImmOffset = 0x01u;

inline constexpr SignatureSpec kKeymapLoadTable{
    "KEYMAP_LOAD_TABLE",
    ".text",
    "BF ?? ?? ?? ?? 8B 07 8D 4C 24 4C 50 83 CB FF 68"
};
inline constexpr uintptr_t kKeymapLoadTableImmOffset = 0x01u;

inline constexpr SignatureSpec kKeymapLoad{
    "KEYMAP_LOAD",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 5C 53 55 56 57 8B 7C 24 7C 8B F1"
};

// Stage 4 Slice 2 Task 2 (REQ-5: Mission 5b Muted Female Voice Fix)

inline constexpr SignatureSpec kResourceResolvePath{
    "RESOURCE_RESOLVE_PATH",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 81 EC 40 01 00 00 53 8B 9C 24 54 01 00 00 55 56 8B E9 57"
};

// Stage 4 Slice 3 Task 1 (REQ-6 / REQ-7: FoW-Safe Loot Highlight Library Slots)

// Commando_LootArea (0x6FB3E0 RU / 0x6FB420 EN):
//   83 EC 18          sub esp, 0x18
//   A1 [imm32]        mov eax, [g_objectLibrary]   (0x00875A50 RU / 0x00875A60 EN)
inline constexpr SignatureSpec kObjectLibrarySlot{
    "OBJECT_LIBRARY_SLOT",
    ".text",
    "83 EC 18 A1 ?? ?? ?? ?? 55 57 8B F9 8B 68 6C 8B 40 70 3B E8"
};
inline constexpr uintptr_t kObjectLibrarySlotImmOffset = 0x04u;

// PlayerLibrary lookup site (0x5C5C13 RU & EN):
//   8B 0D [disp32]    mov ecx, [g_playerLibrary]   (0x00875A74 RU / 0x00875A84 EN)
inline constexpr SignatureSpec kPlayerLibrarySlot{
    "PLAYER_LIBRARY_SLOT",
    ".text",
    "8B 0D ?? ?? ?? ?? 56 E8 31 FB FF FF 85 C0 74 1D 83 78 48 01 75 17"
};
inline constexpr uintptr_t kPlayerLibrarySlotDispOffset = 0x02u;

// CY2KKIBasicPartyObject::Commando_MoveTo (0x582620 RU & EN) and Commando_StopMove (0x582D00 RU & EN)
// used strictly as passive read-only observers during tactical active pause.
inline constexpr SignatureSpec kCommandoMoveTo{
    "COMMANDO_MOVE_TO",
    ".text",
    "64 A1 00 00 00 00 6A FF 68 ?? ?? 7A 00 50 64 89 25 00 00 00 00 53 55 8B 6C 24 28 56 57 83 FD 06 8B F9 74 05 83 FD 07"
};

inline constexpr SignatureSpec kCommandoStopMove{
    "COMMANDO_STOP_MOVE",
    ".text",
    "64 A1 00 00 00 00 6A FF 68 ?? ?? 7A 00 50 64 89 25 00 00 00 00 53 55 56 8B F1 57 8B 06 FF 90 FC 02 00 00 8A 5C 24 24 8B 6C 24 20"
};

// Object & Terrain LOD selectors (verified 1:1 unique matches in RU & EN v1.1.2.178):
// - kObjectGetActiveLod: CY2K3DObject::GetActiveLOD (0x6E15F0 RU / 0x6E1630 EN)
// - kObjectGetRenderLod: CY2K3DObject::GetRenderLOD(float* outAlpha) (0x6E1F40 RU / 0x6E1F80 EN)
// - kTerrainLodThreshold: Y2K_LS_AreaTree quadtree subdivision threshold `fld [25.0f]` at +0x0F (0x669345 RU = EN)
inline constexpr SignatureSpec kObjectGetActiveLod{
    "OBJECT_GET_ACTIVE_LOD",
    ".text",
    "56 8B F1 8B 86 80 00 00 00 85 C0 75 50 8B 4E 6C 8B 56 70 57 33 FF 3B CA 74 18 D9 01 D8 5E 58 DF E0"
};

inline constexpr SignatureSpec kObjectGetRenderLod{
    "OBJECT_GET_RENDER_LOD",
    ".text",
    "8B 51 6C 56 8B 71 70 57 33 FF 3B D6 74 18 D9 02 D8 59 58 DF E0 F6 C4 01 74 09 83 C2 08 3B D6 75 ED EB 03 8B 7A 04"
};

inline constexpr SignatureSpec kTerrainLodThreshold{
    "TERRAIN_LOD_THRESHOLD",
    ".text",
    "8B 49 08 8B F9 2B FA 89 7C 24 34 DB 44 24 34 D9 05 ?? ?? ?? ?? D8 70 08 D8 7C 24 14 D9 40 08 D8 0D"
};

// Y2K_LS_AreaTree constructor: zeroes 10-slot tile bake queue at [esi+0x0C1C] (ecx=10)
// and initializes per-frame bake limit [esi+0x0C18] to 4 (`mov dword ptr [esi+0x0C18], 4` at +0x17, imm32 at +0x1D).
// Verified 1:1 unique match at 0x666C35 in both RU & EN v1.1.2.178.
inline constexpr SignatureSpec kTerrainTileBakeLimit{
    "TERRAIN_TILE_BAKE_LIMIT",
    ".text",
    "8D BE 1C 0C 00 00 B9 0A 00 00 00 33 C0 C7 86 10 0C 00 00 00 00 00 80 C7 86 18 0C 00 00 04 00 00 00 F3 AB 88 86 45 0C 00 00"
};

// Stage 6 HD Content / PBR Texture & Model Tagging (verified 1:1 unique RU = EN v1.1.2.178):
inline constexpr SignatureSpec kLoadTextureFromStream{
    "LOAD_TEXTURE_FROM_STREAM",
    ".text",
    "6A FF 68 ?? C6 7A 00 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 5C 8A 44 24 7C 53 55 56 89"
};

inline constexpr SignatureSpec kObjectsMgrLoadObject{
    "OBJECTS_MGR_LOAD_OBJECT",
    ".text",
    "6A FF 68 ?? CA 7A 00 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 81 EC FC 00 00 00 53 55 56 57 8B"
};

inline constexpr SignatureSpec kMesh3dCtor{
    "MESH_3D_CTOR",
    ".text",
    "51 56 8B F1 E8 97 D8 FF FF 8A 44 24 07 88 46 40 33 C0 89 46 44 89 46 48"
};

inline constexpr SignatureSpec kMesh3dDtor{
    "MESH_3D_DTOR",
    ".text",
    "6A FF 68 ?? ?? 7A 00 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 51 53 56 8B F1 89 74 24 08 C7 06 C8 0A 7D 00 8B 46 38 33 DB C7 44 24"
};

inline constexpr SignatureSpec kMesh3dRender{
    "MESH_3D_RENDER",
    ".text",
    "83 EC 18 55 8B E9 56 8B 45 2C 8B 4D 28 3B C8 74 0F 8B 55 00 50 8B CD FF"
};

inline constexpr SignatureSpec kMesh3dClone{
    "MESH_3D_CLONE",
    ".text",
    "6A FF 68 ?? ?? 7A 00 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 0C 55 56 8B F1 6A 54 C7 44 24 0C 00 00 00 00 E8 ?? B6 12 00 83"
};

// Stage 5.6 Dynamic Blast/Fire Grass Cutout & Sidecar Save/Load Hooks (verified 1:1 unique RU == EN v1.1.2.178):
inline constexpr SignatureSpec kFxEx01Tick{
    "FX_EX01_TICK",
    ".text",
    "A0 ?? ?? ?? ?? 56 A8 20 57 8B F1 74 33 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 08 50 68 98 00 00 00"
};

inline constexpr SignatureSpec kFxExpPart01Tick{
    "FX_EXPPART01_TICK",
    ".text",
    "55 8B EC 83 E4 F8 81 EC 44 01 00 00 A0 ?? ?? ?? ?? 53 B3 20 56 84 C3 57 8B F1 74 33 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 08 50 68 19 01 00 00"
};

inline constexpr SignatureSpec kFxShellHitTick{
    "FX_SHELLHIT_TICK",
    ".text",
    "A0 ?? ?? ?? ?? 83 EC 14 53 B3 20 56 57 84 C3 8B F1 74 30 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 08 50 6A 19 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 04 50 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 10 8B 46 38 8B 4E 3C 3B C1 76 09 3B 46 40 0F 86 22 02 00 00"
};

inline constexpr SignatureSpec kFxFireShape01Tick{
    "FX_FIRESHAPE01_TICK",
    ".text",
    "A0 ?? ?? ?? ?? 56 A8 20 8B F1 74 33 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 08 50 68 D0 00 00 00"
};

inline constexpr SignatureSpec kFxFire01Tick{
    "FX_FIRE01_TICK",
    ".text",
    "A0 ?? ?? ?? ?? 83 EC 14 53 B3 20 55 56 84 C3 57 8B F1 74 69 68 ?? ?? ?? ?? 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 08 50 6A 1A"
};

inline constexpr SignatureSpec kMissionLoad{
    "MISSION_LOAD",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 70 53 55 8B E9 56 57 89 6C 24 18 8D BD A0 00 00 00"
};

inline constexpr SignatureSpec kMissionSave{
    "MISSION_SAVE",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 4C 53 56 57 8B F1 33 DB 8D 4C 24 10 89 5C 24 60"
};

// Capture-mode dev spawner & ground picker signatures (verified 1:1 unique RU + EN v1.1.2.178):
// - kObjLibCreateObject: CY2KKIObjectLibrary::CreateObject (0x5AA090 RU == EN)
// - kObjLibRemoveObject: CY2KKIObjectLibrary::RemoveObject (0x5AAEE0 RU == EN)
// - kObjSetFlagF0: CY2KKIBasicObject::SetFlagF0 (0x57C100 RU == EN)
// - kObjCheckCollision: CY2KKIBasicObject::CheckCollision (0x57A1A0 RU == EN)
// - kRetailOperatorDeleteSite: call to retail operator delete at +0x05 (0x5660C9 -> 0x7565C0 RU / 0x756600 EN)
// - kMinimapRefresh1: MinimapMgr refresh pass 1 (0x6E3AE0 RU / 0x6E3B20 EN)
// - kMinimapRefresh2: MinimapMgr refresh pass 2 (0x6E3B40 RU / 0x6E3B80 EN)
// - kWorldPickR1Site: g_world slot imm32 at +0x13 (0x880F88 RU / 0x880F98 EN) & PickR1 E8 call at +0x19 (0x6861F0 RU == EN)
inline constexpr SignatureSpec kObjLibCreateObject{
    "OBJ_LIB_CREATE_OBJECT",
    ".text",
    "53 8B 5C 24 08 56 57 8B F9 53 8B 4F 18 E8 ?? ?? ?? ?? 8B F0 85 F6 75 3A"
};

inline constexpr SignatureSpec kObjLibRemoveObject{
    "OBJ_LIB_REMOVE_OBJECT",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 10 55 8B 6C 24 24 56 8B F1 55 89 74 24 0C E8 ?? ?? ?? ?? 84 C0 75 75"
};

inline constexpr SignatureSpec kObjSetFlagF0{
    "OBJ_SET_FLAG_F0",
    ".text",
    "8A 44 24 04 88 81 F0 00 00 00 C2 04 00"
};

inline constexpr SignatureSpec kObjCheckCollision{
    "OBJ_CHECK_COLLISION",
    ".text",
    "56 8B F1 8B 06 FF 90 30 01 00 00 6A 00 8B CE E8 ?? ?? ?? ?? 84 C0 75 3C 6A 04"
};

inline constexpr SignatureSpec kRetailOperatorDeleteSite{
    "RETAIL_OPERATOR_DELETE_SITE",
    ".text",
    "8B 54 24 14 52 E8 ?? ?? ?? ?? 8B 4C 24 24 83 C4 04 64 89 0D 00 00 00 00 5F 5E 5B 83 C4 20 C2 0C 00"
};
inline constexpr uintptr_t kRetailOperatorDeleteCallOffset = 0x05u;
inline constexpr uintptr_t kRetailOperatorDeleteNextOffset = 0x0Au;

inline constexpr SignatureSpec kMinimapRefresh1{
    "MINIMAP_REFRESH_1",
    ".text",
    "8D 41 34 56 50 E8 ?? ?? ?? ?? 8B F0 85 F6 7D 3D F6 05 ?? ?? ?? ?? 01"
};

inline constexpr SignatureSpec kMinimapRefresh2{
    "MINIMAP_REFRESH_2",
    ".text",
    "51 53 55 56 57 8B F9 8B 4F 60 89 7C 24 10 8B 77 64 8D 57 5C 8B C6 3B C6 74 28"
};

inline constexpr SignatureSpec kWorldPickR1Site{
    "WORLD_PICK_R1_SITE",
    ".text",
    "8B 54 24 34 8B 44 24 30 8D 4C 24 10 89 5C 24 28 51 8B 0D ?? ?? ?? ?? 52 50 E8 ?? ?? ?? ??"
};
inline constexpr uintptr_t kWorldPickR1WorldSlotImmOffset = 0x13u;
inline constexpr uintptr_t kWorldPickR1CallOffset = 0x19u;
inline constexpr uintptr_t kWorldPickR1NextOffset = 0x1Eu;

// Stage 8 GPU-skinned PBR combat character hooks & texture table anchor
// (verified 1:1 unique RU + EN v1.1.2.178):
// - kY2kItemRender: CY2KItem::Render (0x006E1650 RU / 0x006E1690 EN)
// - kC3dNodeRender: C3DNode::Render (0x0062ACF0 RU == EN)
// - kC3dNodeDtor: C3DNode::~C3DNode (0x0062AB10 RU == EN)
// - kC3dNodeAnimEvaluate: C3DNodeAnim::Evaluate (0x0063EEF0 RU == EN)
// - kCharTexLoadTexture: CharTexMgr::LoadTexture anchor (0x00573020 RU == EN;
//   decodes g_charTexTable VA at +0x20 -> 0x0084B3D8, 192 entries x 0x11C stride)
inline constexpr SignatureSpec kY2kItemRender{
    "Y2K_ITEM_RENDER",
    ".text",
    "81 EC 98 00 00 00 53 55 8B D9 56 57 33 FF 8B 83 80 00 00 00 33 F6 3B C7 0F 84 ?? ?? ?? ?? F6 43 30 20"
};

inline constexpr SignatureSpec kC3dNodeRender{
    "C3D_NODE_RENDER",
    ".text",
    "83 EC 40 53 56 8B F1 57 8B 46 2C 8B 4E 28 3B C8 74 0E 8B 16 50 8B CE FF 52 64 8B 46 2C 89 46 28 A1 ?? ?? ?? ?? 8D 54 24"
};

inline constexpr SignatureSpec kC3dNodeDtor{
    "C3D_NODE_DTOR",
    ".text",
    "6A FF 68 ?? ?? 7A 00 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 0C 53 55 56 8B F1 57 89 74 24 10 C7 06 48 0A 7D 00"
};

inline constexpr SignatureSpec kC3dNodeAnimEvaluate{
    "C3D_NODE_ANIM_EVALUATE",
    ".text",
    "81 EC 18 01 00 00 53 55 56 8B F1 57 8B 46 1C 85 C0 0F 84 ?? ?? ?? ?? 8B 4E 20 2B C8 B8 31 0C C3"
};

inline constexpr SignatureSpec kCharTexLoadTexture{
    "CHAR_TEX_LOAD_TEXTURE",
    ".text",
    "8B 44 24 04 81 EC 04 01 00 00 8D 4C 24 00 55 56 8D 34 C0 57 C1 E6 03 2B F0 33 FF C1 E6 02 8D 86 ?? ?? ?? ?? 50"
};
inline constexpr uintptr_t kCharTexLoadTextureTableLeaOffset = 0x1Eu;
inline constexpr uintptr_t kCharTexLoadTextureTableDispOffset = 0x20u;
inline constexpr uint32_t kCharTexTableEntryCount = 192u;
inline constexpr uint32_t kCharTexTableEntryStride = 0x11Cu;

// Vehicle-attached character TempNode_1 lifecycle hooks (Stage 8 boarding & open-vehicle crew):
// - kCharDetachTempNode: CY2KKIChar::DetachTempNode (0x006FDA20 RU / 0x006FDA60 EN)
// - kCharAttachTempNode: CY2KKIChar::AttachTempNode (0x006FDA90 RU / 0x006FDAD0 EN)
inline constexpr SignatureSpec kCharDetachTempNode{
    "CHAR_DETACH_TEMP_NODE",
    ".text",
    "56 57 8B F1 E8 87 5E FF FF 8A 86 0C 03 00 00 8B BE D4 02 00 00 84 C0 8A 86 0D 03 00 00 74 06 84"
};

inline constexpr SignatureSpec kCharAttachTempNode{
    "CHAR_ATTACH_TEMP_NODE",
    ".text",
    "6A FF 68 ?? 17 7B 00 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 51 53 56 8B F1 33 DB 57 38 9E 0C 03 00 00"
};
// Inside kC3dNodeRender (0x0062ACF0): A1 [disp32] at +0x20 loads IDirect3DDevice7* g_d3dDeviceGlobal
// (0x00875B04 RU / 0x00875B14 EN).
inline constexpr uintptr_t kC3dNodeRenderD3dDeviceMovOpcodeOffset = 0x20u;
inline constexpr uintptr_t kC3dNodeRenderD3dDeviceSlotDispOffset = 0x21u;

// CDXFont / CUICaption glyph-atlas growth UV-invariance & 4K cap signatures (RU == EN v1.1.2.178):
// - kDxFontAllocAtlasSlot: CDXFont::AllocAtlasSlot (0x006332F0; 0x400 caps at +0x64 and +0xA0)
// - kDxFontGrowAtlas: CDXFont::GrowAtlas (0x00633570)
// - kUiCaptionDtor: CUICaption::~CUICaption (0x00698A00)
// - kUiCaptionFormatText: CUICaption::FormatText (0x00698C40)
// - kUiCaptionRender: CUICaption::Render (0x00699250)
inline constexpr SignatureSpec kDxFontAllocAtlasSlot{
    "DXFONT_ALLOC_ATLAS_SLOT",
    ".text",
    "8B 44 24 04 53 8B 5C 24 10 55 8B 6C 24 10 56 57 8B F1 53 33 FF 8B 4E 10 8B 56 0C 55 50 8B 46 08"
};
inline constexpr uintptr_t kDxFontAllocAtlasCap1Offset = 0x64u;
inline constexpr uintptr_t kDxFontAllocAtlasCap2Offset = 0xA0u;

inline constexpr SignatureSpec kDxFontGrowAtlas{
    "DXFONT_GROW_ATLAS",
    ".text",
    "83 EC 20 53 55 8B E9 56 57 33 FF 8B 45 0C 33 DB 83 F8 08 89 7C 24 14 89 7C 24 18 B9 01 00 00 00"
};

inline constexpr SignatureSpec kUiCaptionDtor{
    "UI_CAPTION_DTOR",
    ".text",
    "6A FF 68 ?? E6 7A 00 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 51 53 56 8B F1 89 74 24 08 C7 06 90 1F 7D 00"
};

inline constexpr SignatureSpec kUiCaptionFormatText{
    "UI_CAPTION_FORMAT_TEXT",
    ".text",
    "83 EC 24 55 8B E9 8A 45 58 84 C0 0F 84 F9 01 00 00 8B 85 28 01 00 00 85 C0 75 05 B8 54 65 7B 00"
};

inline constexpr SignatureSpec kUiCaptionRender{
    "UI_CAPTION_RENDER",
    ".text",
    "83 EC 30 53 8B D9 8B 4C 24 38 8B C1 8B 10 89 54 24 24 8B 50 04 89 54 24 28 8B 50 08 89 54 24 2C"
};

// DirectSound SFX master volume (VolSound) hooks (RU == EN v1.1.2.178):
// - kSoundBufferCtor: CSoundBuffer::ctor (0x006A78E0)
// - kSoundBufferRelease: CSoundBuffer::Release (0x006A79D0)
// - kSoundBufferSetVolume: CSoundBuffer::SetVolume (0x006A7BA0)
// - kOptionsSetVolume: COptions::SetVolume (0x006C7D20)
// - kOptionsSoundSlider: OptionsPanel::OnSoundSliderChanged (0x00506430; A1 [g_appGlobal] at +0x01)
inline constexpr SignatureSpec kSoundBufferCtor{
    "SOUND_BUFFER_CTOR",
    ".text",
    "8A 44 24 14 8B 54 24 08 56 8B F1 8B 4C 24 08 88 46 1C 8B 44 24 10 C7 06 84 28 7D 00 89 4E 14 89"
};

inline constexpr SignatureSpec kSoundBufferRelease{
    "SOUND_BUFFER_RELEASE",
    ".text",
    "56 57 8B F1 E8 87 FF FF FF 8B F8 8B 46 08 85 C0 74 0D 8B 08 50 FF 51 08 C7 46 08 00 00 00 00 8B"
};

inline constexpr SignatureSpec kSoundBufferSetVolume{
    "SOUND_BUFFER_SET_VOLUME",
    ".text",
    "8A 41 1D 8B 54 24 04 84 C0 89 51 18 74 05 33 C0 C2 04 00 8B 41 08 56 52 50 8B 08 FF 51 3C 8B F0"
};

inline constexpr SignatureSpec kOptionsSetVolume{
    "OPTIONS_SET_VOLUME",
    ".text",
    "8B 44 24 04 83 E8 00 74 1D 48 74 10 48 75 1E 8B 44 24 08 89 81 80 00 00 00 C2 08 00 8B 54 24 08"
};

inline constexpr SignatureSpec kOptionsSoundSlider{
    "OPTIONS_SOUND_SLIDER",
    ".text",
    "51 A1 ?? 5B 87 00 53 56 8B F1 8B 98 B4 00 00 00 57 8D 8E DC 25 00 00 E8 14 F6 FE FF D9 5C 24 0C"
};
inline constexpr uintptr_t kOptionsSoundSliderAppMovOpcodeOffset = 0x01u;
inline constexpr uintptr_t kOptionsSoundSliderAppSlotDispOffset = 0x02u;

// Stage 9 Wave 1 retail VFX Render hooks (verified 1:1 unique RU == EN v1.1.2.178):
// - kTracerAmmoRender: Y2KFX_TracerAmmo::Render (0x00695870)
// - kBulletHitRender: Y2KFX_BulletHit::Render (0x0068B150)
// - kBulletHitLsRender: Y2KFX_BulletHitLS::Render (0x0068B8D0)
inline constexpr SignatureSpec kTracerAmmoRender{
    "TRACER_AMMO_RENDER",
    ".text",
    "81 EC 8C 00 00 00 53 56 8B F1 57 8B 46 2C 8B 4E 28 3B C8 74 0E 8B 16 50"
};

inline constexpr SignatureSpec kBulletHitRender{
    "BULLET_HIT_RENDER",
    ".text",
    "83 EC 40 53 56 57 8B F9 8B 47 2C 8B 4F 28 3B C8 74 0E 8B 17 50 8B CF FF 52 64 8B 47 2C 89 47 28 8B 4F 38 8B 57 3C 33 C0 3B CA 0F 86 78 02 00 00"
};

inline constexpr SignatureSpec kBulletHitLsRender{
    "BULLET_HIT_LS_RENDER",
    ".text",
    "83 EC 40 53 56 57 8B F9 8B 47 2C 8B 4F 28 3B C8 74 0E 8B 17 50 8B CF FF 52 64 8B 47 2C 89 47 28 8B 4F 38 8B 57 3C 33 C0 3B CA 0F 86 64 02 00 00"
};

// Stage 9 Wave 2 retail Weather Render hook (verified 1:1 unique RU == EN v1.1.2.178):
// - kWeatherRainRender: CDXAWeatherFX_Rain::Render (0x0064F390; renders both rain and snow)
inline constexpr SignatureSpec kWeatherRainRender{
    "WEATHER_RAIN_RENDER",
    ".text",
    "83 EC 50 A1 ?? ?? ?? ?? 53 55 56 8D 54 24 1C 57 8B F1 C7 44 24 20 00 00 80 3F C7 44 24 24 00 00 00 00 C7 44"
};

// Decodes the 32-bit global CY2KKIObjectLibrary* slot VA from a kObjectLibrarySlot match.
inline std::optional<uint32_t> DecodeObjectLibrarySlotVa(
    const uint8_t* matchBytes,
    size_t maxBytes
) noexcept {
    if (!matchBytes || maxBytes < kObjectLibrarySlotImmOffset + sizeof(uint32_t)) {
        return std::nullopt;
    }
    if (matchBytes[0] != 0x83u || matchBytes[1] != 0xECu ||
        matchBytes[2] != 0x18u || matchBytes[3] != 0xA1u) {
        return std::nullopt;
    }
    uint32_t slotVa = 0u;
    std::memcpy(&slotVa, matchBytes + kObjectLibrarySlotImmOffset, sizeof(slotVa));
    if (slotVa == 0u) {
        return std::nullopt;
    }
    return slotVa;
}

// Decodes the 32-bit global PlayerLibrary* slot VA from a kPlayerLibrarySlot match.
inline std::optional<uint32_t> DecodePlayerLibrarySlotVa(
    const uint8_t* matchBytes,
    size_t maxBytes
) noexcept {
    if (!matchBytes || maxBytes < kPlayerLibrarySlotDispOffset + sizeof(uint32_t)) {
        return std::nullopt;
    }
    if (matchBytes[0] != 0x8Bu || matchBytes[1] != 0x0Du) {
        return std::nullopt;
    }
    uint32_t slotVa = 0u;
    std::memcpy(&slotVa, matchBytes + kPlayerLibrarySlotDispOffset, sizeof(slotVa));
    if (slotVa == 0u) {
        return std::nullopt;
    }
    return slotVa;
}

// Decodes retail operator delete target VA from a kRetailOperatorDeleteSite match.
inline std::optional<uint32_t> DecodeRetailOperatorDeleteVa(
    const uint8_t* matchBytes,
    size_t maxBytes,
    uint32_t siteVa
) noexcept {
    if (!matchBytes || maxBytes < kRetailOperatorDeleteNextOffset) {
        return std::nullopt;
    }
    if (matchBytes[0] != 0x8Bu || matchBytes[1] != 0x54u ||
        matchBytes[2] != 0x24u || matchBytes[3] != 0x14u ||
        matchBytes[4] != 0x52u || matchBytes[kRetailOperatorDeleteCallOffset] != 0xE8u) {
        return std::nullopt;
    }
    int32_t rel32 = 0;
    std::memcpy(&rel32, matchBytes + kRetailOperatorDeleteCallOffset + 1u, sizeof(rel32));
    const int64_t nextVa =
        static_cast<int64_t>(siteVa) + static_cast<int64_t>(kRetailOperatorDeleteNextOffset);
    const uint32_t targetVa = static_cast<uint32_t>(nextVa + static_cast<int64_t>(rel32));
    if (targetVa == 0u) {
        return std::nullopt;
    }
    return targetVa;
}

// Decodes the 32-bit global g_world* slot VA from a kWorldPickR1Site match.
inline std::optional<uint32_t> DecodeWorldGlobalSlotVa(
    const uint8_t* matchBytes,
    size_t maxBytes
) noexcept {
    if (!matchBytes || maxBytes < kWorldPickR1WorldSlotImmOffset + sizeof(uint32_t)) {
        return std::nullopt;
    }
    if (matchBytes[0x10u] != 0x51u || matchBytes[0x11u] != 0x8Bu || matchBytes[0x12u] != 0x0Du) {
        return std::nullopt;
    }
    uint32_t slotVa = 0u;
    std::memcpy(&slotVa, matchBytes + kWorldPickR1WorldSlotImmOffset, sizeof(slotVa));
    if (slotVa == 0u) {
        return std::nullopt;
    }
    return slotVa;
}

// Decodes PickR1 target VA from a kWorldPickR1Site match.
inline std::optional<uint32_t> DecodeWorldPickR1Va(
    const uint8_t* matchBytes,
    size_t maxBytes,
    uint32_t siteVa
) noexcept {
    if (!matchBytes || maxBytes < kWorldPickR1NextOffset) {
        return std::nullopt;
    }
    if (matchBytes[0x17u] != 0x52u || matchBytes[0x18u] != 0x50u ||
        matchBytes[kWorldPickR1CallOffset] != 0xE8u) {
        return std::nullopt;
    }
    int32_t rel32 = 0;
    std::memcpy(&rel32, matchBytes + kWorldPickR1CallOffset + 1u, sizeof(rel32));
    const int64_t nextVa =
        static_cast<int64_t>(siteVa) + static_cast<int64_t>(kWorldPickR1NextOffset);
    const uint32_t targetVa = static_cast<uint32_t>(nextVa + static_cast<int64_t>(rel32));
    if (targetVa == 0u) {
        return std::nullopt;
    }
    return targetVa;
}

// Decodes g_charTexTable VA from a kCharTexLoadTexture match (lea eax, [esi + disp32] at +0x1E).
inline std::optional<uint32_t> DecodeCharTexTableVa(
    const uint8_t* matchBytes,
    size_t maxBytes
) noexcept {
    if (!matchBytes || maxBytes < kCharTexLoadTextureTableDispOffset + sizeof(uint32_t)) {
        return std::nullopt;
    }
    if (matchBytes[kCharTexLoadTextureTableLeaOffset] != 0x8Du ||
        matchBytes[kCharTexLoadTextureTableLeaOffset + 1u] != 0x86u) {
        return std::nullopt;
    }
    uint32_t tableVa = 0u;
    std::memcpy(&tableVa, matchBytes + kCharTexLoadTextureTableDispOffset, sizeof(tableVa));
    if (tableVa == 0u) {
        return std::nullopt;
    }
    return tableVa;
}

// Achievements System verified 1:1 RU + EN v1.1.2.178 signatures (re/notes/stage_achievements_findings.md).

inline constexpr SignatureSpec kAchApplyDamage{
    "ACH_APPLY_DAMAGE",
    ".text",
    "51 53 55 8B E9 56 57 8A 85 A0 00 00 00 84 C0 0F 84 ?? ?? ?? ?? 6A 01"
};

inline constexpr SignatureSpec kAchApplyWeaponDamage{
    "ACH_APPLY_WEAPON_DAMAGE",
    ".text",
    "83 EC 34 53 55 89 4C 24 08 56 8B 4C 24 48 57 E8 ?? ?? ?? ?? 8B 74 24 48"
};

inline constexpr SignatureSpec kAchApplyExplosionDamage{
    "ACH_APPLY_EXPLOSION_DAMAGE",
    ".text",
    "83 EC 20 D9 44 24 28 33 C0 53 89 44 24 04 89 44 24 10 89 44 24 1C"
};

inline constexpr SignatureSpec kAchFlameConeDmg{
    "ACH_FLAME_CONE_DMG",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 20 8A 44 24 38 53 55 56"
};

inline constexpr SignatureSpec kAchAreaSplashDmg{
    "ACH_AREA_SPLASH_DMG",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 28 D9 44 24 44"
};

inline constexpr SignatureSpec kAchDialogStart{
    "ACH_DIALOG_START",
    ".text",
    "53 56 8B F1 33 DB 57 83 7E 04 FF 74 05 E8 ?? ?? ?? ?? 8B 7C 24 10"
};

inline constexpr SignatureSpec kAchSetMissionExtro{
    "ACH_SET_MISSION_EXTRO",
    ".text",
    "A1 ?? ?? ?? ?? 85 C0 74 0F 8B 41 20 8B 0D ?? ?? ?? ?? 50 E8 ?? ?? ?? ??"
};

inline constexpr SignatureSpec kAchSetSwitch{
    "ACH_SET_SWITCH",
    ".text",
    "83 EC 28 8B 41 44 8B 15 ?? ?? ?? ?? 55 8D 69 40 8B 4C 24 30 56 89 4C 24 28"
};

inline constexpr SignatureSpec kAchMissionStateExecute{
    "ACH_MISSION_STATE_EXECUTE",
    ".text",
    "53 56 8B F1 BB 01 00 00 00 8B 46 20 85 C0 75 0C 8B 0D ?? ?? ?? ??"
};

inline constexpr SignatureSpec kAchMissionConsoleDispatch{
    "ACH_MISSION_CONSOLE_DISPATCH",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 81 EC 58 07 00 00"
};

inline constexpr SignatureSpec kAchBunkerConsoleDispatch{
    "ACH_BUNKER_CONSOLE_DISPATCH",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 81 EC 00 03 00 00"
};

inline constexpr SignatureSpec kAchBasicPartySetPlayer{
    "ACH_BASIC_PARTY_SET_PLAYER",
    ".text",
    "53 8B 5C 24 08 56 8B F1 3B 9E 98 01 00 00 0F 84 ?? ?? ?? ?? 8B 06"
};

inline constexpr SignatureSpec kAchUnitSetPlayer{
    "ACH_UNIT_SET_PLAYER",
    ".text",
    "53 8B 5C 24 08 56 8B F1 3B 9E 98 01 00 00 0F 84 ?? ?? ?? ?? 55 57"
};

inline constexpr SignatureSpec kAchUnitThrowSmoke{
    "ACH_UNIT_THROW_SMOKE",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 10 A0 ?? ?? ?? ?? 53 8B D9 55 A8 40 89 5C 24 10 74 41 8B 43 10 53 50 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 0C 50 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 08 50 68 91 10 00 00"
};

inline constexpr SignatureSpec kAchUnitOnDestroy{
    "ACH_UNIT_ON_DESTROY",
    ".text",
    "6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25 00 00 00 00 83 EC 10 53 55 56 57 8B E9"
};

inline constexpr SignatureSpec kAchCharClimbOnStart{
    "ACH_CHAR_CLIMB_ON_START",
    ".text",
    "64 A1 00 00 00 00 6A FF 68 ?? ?? ?? ?? 50 A0 ?? ?? ?? ?? 64 89 25 00 00 00 00 83 EC 54"
};

inline constexpr SignatureSpec kAchCharFernglasOnStart{
    "ACH_CHAR_FERNGLAS_ON_START",
    ".text",
    "A0 ?? ?? ?? ?? 56 A8 10 8B F1 74 3C 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 04 50 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 08 50 68 AB 00 00 00 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 04 50 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 10 8B CE E8 ?? ?? ?? ?? 8B 06"
};

inline constexpr SignatureSpec kAchCharFernglasOnEnd{
    "ACH_CHAR_FERNGLAS_ON_END",
    ".text",
    "A0 ?? ?? ?? ?? 56 A8 10 8B F1 74 3C 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 04 50 68 ?? ?? ?? ?? E8 ?? ?? ?? ?? 83 C4 08 50 68 C4 00 00 00"
};

inline constexpr SignatureSpec kAchCharPickUpObject{
    "ACH_CHAR_PICK_UP_OBJECT",
    ".text",
    "64 A1 00 00 00 00 6A FF 68 ?? ?? ?? ?? 50 A1 ?? ?? ?? ?? 64 89 25 00 00 00 00 83 EC 34"
};

inline constexpr SignatureSpec kAchRpgCharUseItem{
    "ACH_RPG_CHAR_USE_ITEM",
    ".text",
    "8B 44 24 04 83 EC 08 83 F8 0A 56 8B F1 0F 87 E2 00 00 00 33 C9 8A 88 ?? ?? ?? ?? FF 24 8D ?? ?? ?? ??"
};

inline constexpr SignatureSpec kAchTimeBombExplode{
    "ACH_TIME_BOMB_EXPLODE",
    ".text",
    "56 8B F1 8A 86 B8 01 00 00 84 C0 75 56 8B 06 6A 00 6A 00 6A 00"
};

// Achievements Complex #1 verified 1:1 RU + EN v1.1.2.178 signatures:
// - kAchDiplomacyLookupCallSite: CY2KKIPlayer::GetDiplomacy (0x5C37D0 RU == EN), E8 call at +0x18 -> read-only
//   diplomacy RB-tree lower_bound (0x5C4630 RU == EN). Never call 0x5C37D0 (inserts on miss); call decoded 0x5C4630.
// - kAchBasicObjSetDamageSource: CY2KKIBasicObject::SetDamageSource (0x57CE60 RU == EN), sets [obj+0x6C+0x10/+0x14].
// - kAchMinePlaceCallSite: mine placement call site (RU 0x6FA655 / EN 0x6FA695), E8 call at +0x22 -> 0x57CE60.
// - kAchMineCheckTrigger: CY2KKIMine::CheckTrigger (0x5A6F20 RU == EN); +0x97 loads [mine+0x6C], +0xB4 calls vfunc_1B4.
// - kAchMineExplode: CY2KKIMine::Explode (0x5A7000 RU == EN).
// - kAchUnitFindSmokeWeapon: CY2KKIUnit::FindSmokeWeapon (RU 0x7213A0 / EN 0x7213E0).
// - AreaSplashDmg caller sites (all 8 E8 call sites targeting 0x56D9A0 RU == EN).
inline constexpr SignatureSpec kAchDiplomacyLookupCallSite{
    "ACH_DIPLOMACY_LOOKUP_CALL_SITE",
    ".text",
    "83 EC 10 56 57 8B B9 94 00 00 00 8D B1 90 00 00 00 8D 44 24 1C 8B CE 50 E8 ?? ?? ?? ?? 8B 4E 04 8B 54 24 1C 3B C1"
};
inline constexpr uintptr_t kAchDiplomacyLookupCallOffset = 0x18u;
inline constexpr uintptr_t kAchDiplomacyLookupNextOffset = 0x1Du;

inline constexpr SignatureSpec kAchBasicObjSetDamageSource{
    "ACH_BASIC_OBJ_SET_DAMAGE_SOURCE",
    ".text",
    "8B 44 24 04 83 C1 6C 50 E8 ?? ?? ?? ?? C2 04 00"
};

inline constexpr SignatureSpec kAchMinePlaceCallSite{
    "ACH_MINE_PLACE_CALL_SITE",
    ".text",
    "8B 8F 98 01 00 00 51 8B CE E8 ?? ?? ?? ?? 6A 0A 8B CE E8 ?? ?? ?? ?? 84 C0 0F 84 AE FE FF FF 57 8B CE E8 ?? ?? ?? ?? E9 A1 FE FF FF"
};
inline constexpr uintptr_t kAchMinePlaceCallOffset = 0x22u;
inline constexpr uintptr_t kAchMinePlaceNextOffset = 0x27u;

inline constexpr SignatureSpec kAchMineCheckTrigger{
    "ACH_MINE_CHECK_TRIGGER",
    ".text",
    "56 57 8B F1 E8 ?? ?? ?? ?? 84 C0 0F 85 C4 00 00 00 8B 06 8B CE FF 50 44 E8 ?? ?? ?? ?? 8B 16 8B CE 8B F8 FF 52 40"
};
inline constexpr uintptr_t kAchMineTriggerDamageSrcLeaOffset = 0x97u;
inline constexpr uintptr_t kAchMineTriggerVfunc1B4CallOffset = 0xB4u;

inline constexpr SignatureSpec kAchMineExplode{
    "ACH_MINE_EXPLODE",
    ".text",
    "56 57 8B F1 6A 00 6A 00 6A 00 8B 06 68 A3 86 01 00 FF 90 84 01 00 00 8B 16 6A 00 8B CE C6 86 B8 01 00 00 01"
};

inline constexpr SignatureSpec kAchUnitFindSmokeWeapon{
    "ACH_UNIT_FIND_SMOKE_WEAPON",
    ".text",
    "56 57 8B F9 33 F6 E8 ?? ?? ?? ?? 85 C0 7E 43 56 8B CF E8 ?? ?? ?? ?? 84 C0 74 2B 56 8B CF E8 ?? ?? ?? ?? 8B 48 14 81 F9 8C 00 00 00"
};

inline constexpr SignatureSpec kAchBasicObjDestroySplashSite{
    "ACH_BASIC_OBJ_DESTROY_SPLASH_SITE",
    ".text",
    "8B 04 B8 8D 4E 6C 56 51 8B 50 10 8B CA 89 54 24 18 8B 50 0C 8B 06 51 51 51 51 52 8B CE FF 50 48"
};
inline constexpr uintptr_t kAchBasicObjDestroySplashCallOffset = 0x3Au;
inline constexpr uintptr_t kAchBasicObjDestroySplashRetOffset  = 0x3Fu;

inline constexpr SignatureSpec kAchRocketSplashSite1{
    "ACH_ROCKET_SPLASH_SITE_1",
    ".text",
    "FF 52 48 8B 06 51 8B CE D9 1C 24 FF 50 44 8B 16 51 8B CE D9 1C 24 FF 52 40 51 D9 1C 24 E8 ?? ?? ?? ?? 83 C4 28 89 9E 88 01 00 00"
};
inline constexpr uintptr_t kAchRocketSplashSite1CallOffset = 0x1Du;
inline constexpr uintptr_t kAchRocketSplashSite1RetOffset  = 0x22u;

inline constexpr SignatureSpec kAchRocketSplashSite2{
    "ACH_ROCKET_SPLASH_SITE_2",
    ".text",
    "51 DF 6C 24 38 8B 4C 24 4C D9 1C 24 50 8B 44 24 48 51 52 50 E8 ?? ?? ?? ?? 83 C4 28 C7 86 88 01 00 00 FF FF FF FF"
};
inline constexpr uintptr_t kAchRocketSplashSite2CallOffset = 0x14u;
inline constexpr uintptr_t kAchRocketSplashSite2RetOffset  = 0x19u;

// CY2KKIRocket direct-hit vfunc +0x1AC (ApplyWeaponDamage) call site (0x005C957D RU == EN):
// call [eax+0x1AC] at +0x09 (0x005C9586), return address at +0x0F (0x005C958C).
inline constexpr SignatureSpec kAchRocketDirectHitSite{
    "ACH_ROCKET_DIRECT_HIT_SITE",
    ".text",
    "8B 03 8D 4E 6C 51 55 8B CB FF 90 AC 01 00 00 3B EF 0F 84 ?? ?? ?? ?? D9 85 84 00 00 00"
};
inline constexpr uintptr_t kAchRocketDirectHitCallOffset = 0x09u;
inline constexpr uintptr_t kAchRocketDirectHitRetOffset  = 0x0Fu;

inline constexpr SignatureSpec kAchWeaponSplashSite1{
    "ACH_WEAPON_SPLASH_SITE_1",
    ".text",
    "8D 46 4C 53 50 8B 86 9C 00 00 00 51 8B 8E AC 00 00 00 52 8B 96 98 00 00 00 50 8B 86 94 00 00 00 51 51 8B 8E 90 00 00 00 D9 1C 24 52 50 51 E8 ?? ?? ?? ??"
};
inline constexpr uintptr_t kAchWeaponSplashSite1CallOffset = 0x2Eu;
inline constexpr uintptr_t kAchWeaponSplashSite1RetOffset  = 0x33u;

inline constexpr SignatureSpec kAchWeaponSplashSite2{
    "ACH_WEAPON_SPLASH_SITE_2",
    ".text",
    "8D 56 4C 89 4C 24 10 8B 4C 24 38 57 52 8B 17 50 51 55 53 51 8B CF D9 1C 24 FF 52 48"
};
inline constexpr uintptr_t kAchWeaponSplashSite2CallOffset = 0x36u;
inline constexpr uintptr_t kAchWeaponSplashSite2RetOffset  = 0x3Bu;

inline constexpr SignatureSpec kAchWeaponSplashSite3{
    "ACH_WEAPON_SPLASH_SITE_3",
    ".text",
    "83 C6 4C D8 E9 6A 00 56 50 8B 44 24 50 D9 5C 24 2C 51 52 DD D8 DD D8 DD D8 D9 44 24 44 D8 0D ?? ?? ?? ?? 8B 54 24 3C 50"
};
inline constexpr uintptr_t kAchWeaponSplashSite3CallOffset = 0x37u;
inline constexpr uintptr_t kAchWeaponSplashSite3RetOffset  = 0x3Cu;

inline constexpr SignatureSpec kAchWeaponSplashSite4{
    "ACH_WEAPON_SPLASH_SITE_4",
    ".text",
    "8D 46 4C 6A 00 D8 E9 50 8B 44 24 48 51 8B 4C 24 50 D9 5C 24 2C 52 8B 54 24 30 DD D8 DD D8 DD D8 D9 44 24 40"
};
inline constexpr uintptr_t kAchWeaponSplashSite4CallOffset = 0x3Bu;
inline constexpr uintptr_t kAchWeaponSplashSite4RetOffset  = 0x40u;

inline constexpr SignatureSpec kAchWeaponSplashSite5{
    "ACH_WEAPON_SPLASH_SITE_5",
    ".text",
    "8D 46 4C 53 50 8B 44 24 34 51 8B 4C 24 3C 52 8B 54 24 28 50 8B 44 24 24 51 51 8B 4C 24 50 D9 1C 24 52 50 51 E8 ?? ?? ?? ?? 83 C4 28"
};
inline constexpr uintptr_t kAchWeaponSplashSite5CallOffset = 0x24u;
inline constexpr uintptr_t kAchWeaponSplashSite5RetOffset  = 0x29u;

inline constexpr uintptr_t kAchSetMissionExtroCtxSlotDispOffset = 0x01u;

// Decodes a rel32 E8 call target VA at callOffset inside an AoB match.
inline std::optional<uint32_t> DecodeRel32CallTargetVa(
    const uint8_t* matchBytes,
    size_t maxBytes,
    uint32_t siteVa,
    uintptr_t callOffset
) noexcept {
    if (!matchBytes || maxBytes < callOffset + 5u) {
        return std::nullopt;
    }
    if (matchBytes[callOffset] != 0xE8u) {
        return std::nullopt;
    }
    int32_t rel32 = 0;
    std::memcpy(&rel32, matchBytes + callOffset + 1u, sizeof(rel32));
    const int64_t nextVa =
        static_cast<int64_t>(siteVa) + static_cast<int64_t>(callOffset + 5u);
    const uint32_t targetVa = static_cast<uint32_t>(nextVa + static_cast<int64_t>(rel32));
    if (targetVa == 0u) {
        return std::nullopt;
    }
    return targetVa;
}

// Decodes the read-only diplomacy RB-tree lower_bound target VA (0x5C4630 RU == EN)
// from a kAchDiplomacyLookupCallSite match without ever calling inserting 0x5C37D0.
inline std::optional<uint32_t> DecodeAchDiplomacyLowerBoundVa(
    const uint8_t* matchBytes,
    size_t maxBytes,
    uint32_t siteVa
) noexcept {
    if (!matchBytes || maxBytes < kAchDiplomacyLookupNextOffset) {
        return std::nullopt;
    }
    if (matchBytes[0] != 0x83u || matchBytes[1] != 0xECu || matchBytes[2] != 0x10u ||
        matchBytes[kAchDiplomacyLookupCallOffset] != 0xE8u) {
        return std::nullopt;
    }
    return DecodeRel32CallTargetVa(matchBytes, maxBytes, siteVa, kAchDiplomacyLookupCallOffset);
}

// Decodes the global mission-context pointer slot VA checked by CY2KKIEvent_SetMissionExtro::Execute
// (`A1 [slotVa]; 85 C0; 74 0F` at kAchSetMissionExtro + 0x00).
inline std::optional<uint32_t> DecodeAchMissionExtroContextSlotVa(
    const uint8_t* matchBytes,
    size_t maxBytes
) noexcept {
    if (!matchBytes || maxBytes < 9u) {
        return std::nullopt;
    }
    if (matchBytes[0] != 0xA1u || matchBytes[5] != 0x85u || matchBytes[6] != 0xC0u ||
        matchBytes[7] != 0x74u) {
        return std::nullopt;
    }
    uint32_t slotVa = 0u;
    std::memcpy(&slotVa, matchBytes + kAchSetMissionExtroCtxSlotDispOffset, sizeof(slotVa));
    if (slotVa == 0u) {
        return std::nullopt;
    }
    return slotVa;
}

inline constexpr size_t kStage1And2SignatureCount = 72;

inline constexpr std::array<SignatureSpec, 197> kAllSignatures{{
    kTraceFileCreateCall,
    kWindowSetup,
    kCreateWindowSite,
    kMessageHandlerMinimize1,
    kMinimize2,
    kWmSizeStyle,
    kWmActivateAppStyle,
    kRenderFrame,
    kSurfaceBusyCheck,
    kOptionGetter,
    kIntroCheck,
    kArchiveOpen,
    kSoundLookupCall,
    kCamTick,
    kCamWheelRay,
    kCamContinuousRay,
    kCamIntegrate,
    kMissionInputAllowed,
    kUiModalQuery,
    kMissionTick,
    kMissionCleanup,
    kMissionDestructor,
    kPauseSpCallBlock,
    kPauseSpMpBranch,
    kMissionCommandForward,
    kMissionTimerPartialPause,
    kKiMissionTick,
    kLandscapeTick,
    kWeatherTick,
    kGlobalEffectsTick,
    kMissionStartFinal,
    kEventDispatcher,
    kSetCursorAxis,
    kUiRectTransform,
    kDxuiCursors,
    kUiCaption,
    kUiControl,
    kUiPanel,
    kBinkPlayer,
    kSelectorUi,
    kMinimapA,
    kMinimapB,
    kMinimapC,
    kMinimapD,
    kMinimapE,
    kCamEvent,
    kUiPopupClamp,
    kPickR1Anchor,
    kPickR2Anchor,
    kPickR3Anchor,
    kPickR4Anchor,
    kSelectionBoxHit,
    kObjectUiProject,
    kInitializeFonts,
    kRenderClearCall,
    kContainerInit,
    kRootRender,
    kHardcodedRootClip,
    kUiSetPos,
    kUiSetSize,
    kMissionOverlay264,
    kMissionOverlay268,
    kDragLayerSize,
    kDragInitSetPos,
    kDragMoveSetPos,
    kMissionLayoutLoadCall,
    kMissionRender,
    kBunkerRender,
    kStartRender,
    kStartSkyCallSite,
    kLandscapeRender,
    kStockShadowRttGen,
    kCRouterTick,
    kCRouterStartJob,
    kCRouterStep,
    kCRouterBeginSearch,
    kCRouterSearchSlice,
    kCRouterMoveCost,
    kCRouterBuildWaypoints,
    kCRouterDeliverPath,
    kFootprintCost,
    kUnitPathCalcSmoothPath,
    kCharMoveTick,
    kCharMoveTryNextSeg,
    kVehMoveTick,
    kVehMoveMovement,
    kVehMoveAdvance,
    kVehMoveWait,
    kVehMoveInitSeg,
    kMissionWorldGeometryEnd,
    kMissionWorldEnd,
    kBunkerWorldGeometryEnd,
    kBunkerWorldEnd,
    kLandscapeRenderPass2,
    kGuiRender,
    kMissionSelectorRender,
    kFxLight27Render,
    kFxLight27Load,
    kFxLight29Render,
    kFxParticleWrapperRender,
    kFxParticleRenderCallSite,
    kFxFireShape01Render,
    kFxEx01Render,
    kWeaponFlashToggle,
    kEditFocusGain,
    kEditFocusLoss,
    kEditDestructor,
    kKeymapGetDefaults,
    kKeymapLoadTable,
    kKeymapLoad,
    kResourceResolvePath,
    kObjectLibrarySlot,
    kPlayerLibrarySlot,
    kCommandoMoveTo,
    kCommandoStopMove,
    kObjectGetActiveLod,
    kObjectGetRenderLod,
    kTerrainLodThreshold,
    kTerrainTileBakeLimit,
    kLoadTextureFromStream,
    kObjectsMgrLoadObject,
    kMesh3dCtor,
    kMesh3dDtor,
    kMesh3dRender,
    kMesh3dClone,
    kFxEx01Tick,
    kFxExpPart01Tick,
    kFxShellHitTick,
    kFxFireShape01Tick,
    kFxFire01Tick,
    kMissionLoad,
    kMissionSave,
    kObjLibCreateObject,
    kObjLibRemoveObject,
    kObjSetFlagF0,
    kObjCheckCollision,
    kRetailOperatorDeleteSite,
    kMinimapRefresh1,
    kMinimapRefresh2,
    kWorldPickR1Site,
    kY2kItemRender,
    kC3dNodeRender,
    kC3dNodeDtor,
    kC3dNodeAnimEvaluate,
    kCharTexLoadTexture,
    kCharDetachTempNode,
    kCharAttachTempNode,
    kDxFontAllocAtlasSlot,
    kDxFontGrowAtlas,
    kUiCaptionDtor,
    kUiCaptionFormatText,
    kUiCaptionRender,
    kSoundBufferCtor,
    kSoundBufferRelease,
    kSoundBufferSetVolume,
    kOptionsSetVolume,
    kOptionsSoundSlider,
    kTracerAmmoRender,
    kBulletHitRender,
    kBulletHitLsRender,
    kWeatherRainRender,
    kAchApplyDamage,
    kAchApplyWeaponDamage,
    kAchApplyExplosionDamage,
    kAchFlameConeDmg,
    kAchAreaSplashDmg,
    kAchDialogStart,
    kAchSetMissionExtro,
    kAchSetSwitch,
    kAchMissionStateExecute,
    kAchMissionConsoleDispatch,
    kAchBunkerConsoleDispatch,
    kAchBasicPartySetPlayer,
    kAchUnitSetPlayer,
    kAchUnitThrowSmoke,
    kAchUnitOnDestroy,
    kAchCharClimbOnStart,
    kAchCharFernglasOnStart,
    kAchCharFernglasOnEnd,
    kAchCharPickUpObject,
    kAchRpgCharUseItem,
    kAchTimeBombExplode,
    kAchDiplomacyLookupCallSite,
    kAchBasicObjSetDamageSource,
    kAchMinePlaceCallSite,
    kAchMineCheckTrigger,
    kAchMineExplode,
    kAchUnitFindSmokeWeapon,
    kAchBasicObjDestroySplashSite,
    kAchRocketSplashSite1,
    kAchRocketSplashSite2,
    kAchRocketDirectHitSite,
    kAchWeaponSplashSite1,
    kAchWeaponSplashSite2,
    kAchWeaponSplashSite3,
    kAchWeaponSplashSite4,
    kAchWeaponSplashSite5,
}};

} // namespace bw::sig
