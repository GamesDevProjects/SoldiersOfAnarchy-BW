# Third-Party Notices & Asset Provenance

Documented: 2026-12-31

All code and replacement assets shipped in **Soldiers of Anarchy: Basov Works** are original clean-room works or derived strictly from permissively licensed / public-domain sources listed below. **Zero** original retail game executables, archives, meshes, textures, or audio from *Soldiers of Anarchy* (2002) are redistributed in this repository.

## Code Libraries (`third_party/`)

- **MinHook** — BSD 2-Clause License (`third_party/minhook/`).
- **stb** (`stb_image.h`) — Public Domain / MIT Dual License (`third_party/stb/`).

## Stage 8 Combat Characters & Animations (`bw_assets/characters/`)

- **Base Humanoid Anatomy & Modular Accessories** (`con_mann`, `con_frau`, `nitro_man`, `monk`, `attach_beret`, `attach_longhair`, `attach_glasses`):
  Derived from **MPFB2 / MakeHuman** human base meshes and verified **CC0 1.0 Universal (Public Domain Dedication)** MakeHuman community packs (`gloves01_cc0.zip`, `pants01_cc0.zip`, and CC0 tactical/hair/eyewear assets), combined with 100% original clean-room procedural garments, armor plates, pouches, robes, and PBR materials.
- **Unborn Knight (`unbornknight`)**:
  100% original clean-room procedural 3D geometry and procedural PBR textures authored in-house for Basov Works.
- **Character Animations (`human_male.bwanim`, `con_frau.bwanim`, `monk.bwanim`, `unbornknight.bwanim`)**:
  Locomotion and utility motion clips retargeted from the **Carnegie Mellon University (CMU) Graphics Lab Motion Capture Database** (free for all uses, including commercial and open-source redistribution) combined with original procedural tactical combat stances, weapon IK, and universal ground-clearance clamping.
- **Character Heads & Body Skins (`bw_assets/characters/textures/`)**:
  Original AI-generated/procedural clean-room PBR albedo, DirectX `-Y` normal, and ORM maps compiled with Microsoft DirectXTex (`texconv`) into DX10 BC7/BC5 DDS.

## Stage 7 Handheld PBR Weapons (`bw_assets/models/weapons/`)

- All 18 handheld weapon and equipment `.glb` meshes (`ak74`, `beretta`, `mp5`, `shotgun`, `dragunow`, `m60`, `rpk`, `uzi`, `rpg7`, `sa7`, `m79`, `armbrust`, `unborn_chaingun`, `unborn_rocketlauncher`, `messer`, `fernglas`, `granate`, `molotow`) and their 54 DX10 BC7/BC5 PBR DDS textures are **100% original clean-room procedural 3D geometry and procedural PBR textures** authored in Blender/Python for Basov Works.
