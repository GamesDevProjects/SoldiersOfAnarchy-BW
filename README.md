# Soldiers of Anarchy: Basov Works

A clean-room binary fix, Windows 10/11 compatibility layer, quality-of-life suite, pathfinding overhaul, and modern Direct3D 11 rendering upgrade for *Soldiers of Anarchy* (Silver Style Entertainment, 2002).

## Scope

This project works strictly on top of an existing legal installation of *Soldiers of Anarchy* using a C++ runtime hook DLL, a native DirectDraw/Direct3D 7 to Direct3D 11 rendering layer, and a clean launcher. It is **not** a source-code decompilation or standalone game distribution.

*Soldiers of Anarchy: Basov Works* targets retail `v1.1.2.178` installations, natively supporting **both** the English retail build and the Russian retail edition (Russobit-M) via runtime pattern resolution without overwriting original game files on disk.

Planned focus areas:

- **Dual-build retail support:** native compatibility with both English and Russian (Russobit-M) `v1.1.2.178` executables out of the box.
- **Windows 10/11 compatibility:** borderless windowed presentation, background focus retention, reliable startup, and clean multi-monitor behavior.
- **Widescreen and HUD adaptation:** proper widescreen aspect ratio scaling and unstretched HUD layouts for modern displays.
- **Camera and quality-of-life fixes:** expanded camera pitch/zoom/speed, active tactical pause, missing sound path fixes, and restored unfinished game features.
- **Pathfinding and squad movement overhaul:** replacing sluggish gridlocks and oscillation with fast single-frame pathing and cooperative unit steering.
- **Modern Direct3D 11 renderer:** custom `ddraw.dll` replacement adding real-time Cascaded Shadow Maps and sharper terrain detail.

## Legal Notice

You must own a legal copy of *Soldiers of Anarchy* to use this project. This repository contains only original clean-room source code and documentation. No original game binaries, `.ubn` archives, textures, icons, audio files, or third-party patch files are distributed here.

## License

- **Project code and documentation:** Copyright (C) 2026 Alexander Basov (Basov Works). Licensed under the [GNU General Public License v3.0 (GPLv3)](LICENSE).
- **Commercial licensing:** if you want to use this project in a commercial release (for example, an official re-release or paid distribution) under terms other than GNU GPLv3, contact [alexander@basov.link](mailto:alexander@basov.link) for a separate commercial license.
- **Contributions (Pull Requests):** by submitting a pull request to this repository, you agree that your contribution is licensed under GNU GPLv3 and grant the repository owner a perpetual, non-exclusive right and license to use, modify, and distribute your contribution, including for commercial purposes and under separate license terms.
