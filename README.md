<p align="center">
  <img src="docs/assets/header_en.png" alt="Soldiers of Anarchy: Basov Works" width="100%">
</p>

<p align="center">
  <strong>English</strong> · <a href="README.ru.md">Русский</a> · <a href="https://github.com/GamesDevProjects/SoldiersOfAnarchy-BW/releases/latest">Latest Release</a>
</p>

# Soldiers of Anarchy: Basov Works

A clean-room Windows 10/11 compatibility layer, native Direct3D 11 renderer, pathfinding overhaul, quality-of-life suite, and launcher for *Soldiers of Anarchy* (Silver Style Entertainment, 2002).

This project runs strictly on top of an existing legal `v1.1.2.178` installation of *Soldiers of Anarchy* using a 32-bit `version.dll` runtime hook, a clean-room `ddraw.dll` DirectDraw/Direct3D 7 to Direct3D 11 renderer, and the open-source Basov Works launcher (`bw_launcher.exe`). Original game files on disk are never modified, and all retail savegames and multiplayer sessions remain 100% compatible.

## Supported Editions

- **English retail (`v1.1.2.178`)**
- **Russian retail, Russobit-M (`v1.1.2.178`)**

Both builds are detected automatically at runtime via signature resolution, with zero third-party wrappers or NoCD cracks required.

## Installation

1. Download the latest archive from [Releases](https://github.com/GamesDevProjects/SoldiersOfAnarchy-BW/releases/latest).
2. Extract all files directly into your *Soldiers of Anarchy* folder (next to `soa.exe`):
   - `bw_launcher.exe` and the `bw_launcher/` folder
   - `version.dll` and `ddraw.dll`
3. Run **`bw_launcher.exe`**, adjust Display, Graphics, or Gameplay options in **Settings** if desired, and press **PLAY**.

*(If you previously used `dgVoodoo2` or another `ddraw.dll` wrapper in this folder, remove `D3DImm.dll` and `dgVoodoo.conf` first so our native Direct3D 11 `ddraw.dll` is used cleanly.)*

## Key Features

### Native Direct3D 11 Renderer (`ddraw.dll`)
- **Zero third-party wrappers:** replaces legacy DirectDraw 7 / Direct3D 7 directly with Direct3D 11 (eliminating black screens, crashes, and mode enumeration failures on Windows 10/11).
- **3-Cascade Real-Time Shadows (CSM):** soft PCF shadows (`1024`, `2048`, or `4096`) across terrain, vehicles, soldiers, buildings, and alpha-tested foliage, replacing the original 128x128 blob shadows.
- **Dynamic Point & Spot Lighting:** real-time illumination on terrain and units from explosions, fires, muzzle flashes, flamethrowers, and light emitters.
- **Depth SSAO & 3D-Only FXAA:** subtle contact occlusion under vehicles and structures plus edge anti-aliasing applied strictly to the 3D scene so 2D HUD fonts and icons stay razor sharp.
- **Terrain Micro-Detail & Adaptive Camera Fog:** crisp procedural surface micro-detail on close-up ground textures, 16x anisotropic filtering, and height-adaptive fog that stays readable when zoomed high.
- **Procedural 3D GPU Grass:** post-apocalyptic procedural grass blades rendered directly on the GPU with pause-aware wind sway, 3-cascade shadow reception, dynamic lighting, and interactive bending under infantry and vehicles (zero external texture assets; configurable via `Off / Low / Medium / High` in the launcher).
- **VSync & Optional Frame Rate Limiter:** steady frame pacing via high-precision QPC timer.

### Display, Widescreen & Stability (`version.dll`)
- **Borderless Fullscreen, Windowed, and Exclusive Fullscreen:** instant Alt+Tab without forced minimizing or window-style corruption on focus loss.
- **Automatic Resolution Sync:** syncs native desktop resolution (or your chosen launcher resolution) to the game's display settings automatically on startup.
- **Unstretched Widescreen HUD & Centered 4:3 Menus:** true circular minimap and edge-reflowed mission HUD with four scale presets (`Large`, `Medium`, `Compact`, `Small`), while classic 4:3 menus and the bunker stay centered at native aspect ratio.
- **Non-Fatal Frame Handling & Live Logging:** recovers gracefully from transient DirectDraw frame refusals and keeps `tracefile.log` readable live with previous-run backup (`tracefile.prev.log`).
- **Original Retail Audio Fixes:** restores 5 missing body-hit sounds (`SchussTreffer_Körper_1..5.wav` CP437/CP1252 archive mismatch), 5 building explosion sounds (`explosion_house_1..5.wav`), and the silently muted female voice line in Mission 5b.

### Pathfinding, Controls & Gameplay Quality of Life
- **Single-Player Smart A* Pathfinding & Deadlock Breaking:** fixes the original 26th-node-drop bug in `CRouter`, accelerates path calculation, adds full-state directional routing, and breaks vehicle traffic jams and oscillation cooperatively (automatically bypassed in multiplayer to preserve 100% lockstep determinism).
- **Tactical Active Pause (Single-Player):** pause the simulation while freely moving the camera, selecting squads, and issuing orders.
- **Expanded Tactical Camera:** zoom higher over the battlefield with zero horizontal zoom-limit drift and 5x `Shift` fast panning.
- **Modern WASD + QE Control Preset:** reversible migration between modern RTS camera controls and the classic 2002 keymap, with text-input focus guards so typing in menus or chat never triggers hotkeys.
- **Fog-of-War-Safe Loot Highlight (`Alt`):** hold `Alt` during missions to highlight visible non-empty crates (gold) and dropped items (cyan) without revealing hidden enemies or mines.
- **Optional Startup Video Skip:** boot straight to the main menu.

## Modern Control Preset Summary

When **Control Preset: Modern** is active (default, switchable back to Classic in the launcher):

| Action | Key |
| :--- | :--- |
| Pan camera | `W`, `A`, `S`, `D` or Arrow keys |
| Rotate camera | `Q`, `E` or `Num 7`, `Num 9` |
| Fast camera pan / zoom | Hold `Shift` |
| Stances (Stand / Crouch / Prone) | `Z`, `X`, `C` |
| Combat (Attack / Stop / Reload) | `F`, `V`, `R` |
| Throw grenade | `Tab` |
| AI stances (Aggressive / Defensive / Passive) | `T`, `Y`, `U` |
| Selection helpers | `G`, `N`, `K`, `,`, `B` |
| Highlight visible loot | Hold `Alt` |
| Tactical Active Pause | `Space` or `Pause` |
| Follow unit camera | `P` |

## Configuration (`soa_bw.ini`)

All common options are available directly inside `bw_launcher.exe` under **Settings** (`Display`, `Graphics`, `Gameplay`). Advanced tuning parameters (such as `SsaoStrength`, `DynamicLightIntensity`, `CameraMaxHeight`, `CameraFastMultiplier`, `RouterStepsPerTick`, and `VehicleWaitTimeoutMs`) can also be customized in `soa_bw.ini` next to `soa.exe`; saving settings from the launcher preserves your custom values.

Procedural grass parameters under `[Terrain]` (`GrassQuality`, `GrassHeight=0.40`, `GrassDensity`, `GrassDistance`, `GrassWind`, `GrassCrackTufts`, and `GrassInteractive`) support live INI hot-reload (~500 ms) so you can adjust height, density, wind, or crack tufts in-mission without restarting the game.

## Building from Source

Requires Windows with Visual Studio (Win32 32-bit x86 MSVC toolset), CMake 3.20+, and Ninja:

```powershell
# From an x86 Visual Studio Developer Command Prompt (vcvars32.bat or vcvarsall.bat amd64_x86)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

The build produces self-contained 32-bit `version.dll` and `ddraw.dll` binaries with no external VC++ redistributable requirement.

## Legal Notice

You must own a legal copy of *Soldiers of Anarchy* to use this project. This repository contains only original clean-room source code, documentation, clean-room launcher assets, and the GPLv3 `bw_launcher.exe` binary built from [Basov Works BWLauncher](https://github.com/GamesDevProjects/bw-launcher). No original retail executables, `.ubn` archives, textures, icons, audio files, or third-party patch files are distributed here.

## Links

- **Basov Works GitHub:** [github.com/GamesDevProjects](https://github.com/GamesDevProjects)
- **YouTube:** [youtube.com/@basovav](https://www.youtube.com/@basovav)
- **VK:** [vk.com/gamesdev_ab](https://vk.com/gamesdev_ab)
- **Boosty:** [boosty.to/gamesdev](https://boosty.to/gamesdev)

## License

- **Project code and documentation:** Copyright (C) 2026 Alexander Basov (Basov Works). Licensed under the [GNU General Public License v3.0 (GPLv3)](LICENSE).
- **Third-party libraries:** vendored components under `third_party/` remain under their original permissive licenses:
  - **MinHook** (`third_party/minhook/`): [BSD 2-Clause License](third_party/minhook/LICENSE.txt) (Tsuda Kageyu; HDE32/HDE64 by Vyacheslav Patkov).
- **Commercial licensing:** if you want to use this project in a commercial release (for example, an official re-release or paid distribution) under terms other than GNU GPLv3, contact [alexander@basov.link](mailto:alexander@basov.link) for a separate commercial license.
- **Contributions (Pull Requests):** by submitting a pull request to this repository, you agree that your contribution is licensed under GNU GPLv3 and grant the repository owner a perpetual, non-exclusive right and license to use, modify, and distribute your contribution, including for commercial purposes and under separate license terms.
