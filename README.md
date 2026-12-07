# Metal Gear Solid: Integral — New 3DS Static Recompilation

> **Status: Feature-Complete Beta (`v0.1.1-beta`)** — A native static recompilation of the PlayStation 1 game *Metal Gear Solid: Integral* (**Disc 1, Disc 2, and Disc 3 VR-Disc**) running on the **New Nintendo 3DS**. All three discs are unified into a single `.3dsx` / `.cia` and the game is **100% completable from start to finish** on New 3DS hardware—including all story stages, boss fights, 16-bit & 24-bit FMV cutscenes, Codec calls, automatic Disc 1 ↔ Disc 2 switching, full Disc 3 VR Missions, controller port swapping, and dual Memory Card saves.

**No copyrighted game assets, prebuilt binaries, or lifted game C sources are included** in this repository—you must build from your own *legally obtained* MODE2/2352 `.bin` disc dumps of *Metal Gear Solid: Integral*.

---

## Features

- **Unified 3-Disc New 3DS Static Recompilation (804 MHz):**
  - Lifts MIPS R3000A machine code from **Disc 1/2 (`SLPM_862.47`, 92 stage overlays)** and **Disc 3 VR-Disc (`SLPM_862.49`, 104 VR overlays)** directly to native ARM11 C code with automatic cross-stage overlay deduplication (~43 MB `.3dsx`).
  - Runs at full New 3DS clock speed (`osSetSpeedupEnable(true)`) with Core 1 enabled (`APT_SetAppCpuTimeLimit(30)`).
  - Building with Disc 3 is optional—if you only own Disc 1 & 2, the builder automatically creates a Disc 1+2 build.
- **MGS1-Styled Bottom Screen UI & Automatic Disc Switching:**
  - Authentic in-game MGS1 Save-Menu-style bottom screen rendered using the game's own bitmap font, with pre-boot **Disc 1 / Disc 2 / Disc 3 (VR)** selection and automatic boot countdown.
  - Seamless **automatic Disc 1 ↔ Disc 2 switching** when prompted in-game (`INSERT DISC 2`), handling virtual shell-open/close and CD table resets automatically.
  - Dedicated touch-only **`CTRL PORT` (`P1` / `P2`)** toggle for Psycho Mantis and other port-swap interactions, plus a toggleable FPS counter (`L + R`, hidden by default).
- **Hor+ 5:3 Widescreen (`400×240`) 3D, Sights & HUD Alignment:**
  - Expands horizontal 3D projection to native `400×240` (`-40..360`) and frames MGS1's 224-line active display cleanly (`-8..232`).
  - Widens 3D frustum culling across the core engine (`DG_Bound`, `DG_Trans`, `DG_Divide`) and every fog stage overlay (Snowfield / Sniper Wolf, Comm Tower, etc.) across all three discs to eliminate widescreen edge pop-in.
  - Extends the PSG1 sniper scope mask, fullscreen fades, vision darkening, NVG/thermal tints, and cutscene letterbox bars across the full 5:3 screen, with corner HUD elements (Life, Boss, Radar, Equip, Weapon) aligned to the widescreen edges.
- **Hardware-Accelerated PICA200 Rendering (`citro3d`):**
  - Translates PS1 `GP0`/`GP1` packets and DMA2 LIFO Ordering Tables into batched `citro3d` draws with 1 MB shadow VRAM, 4/8/15-bit texture & CLUT caching, 8×8 Morton swizzling, per-batch hardware scissoring, and GPU framebuffer post-FX (depth-of-field blur, stealth camo, screen feedback).
- **Full 16-bit & 24-bit PS1 STR/MDEC FMV Playback:**
  - Hardware-accurate DMA0/DMA1 MDEC decoding with fixed-point AAN IDCT, branchless YUV→RGB conversion, 2× CD STR pacing, and scissor-free VRAM display blitting for smooth in-game FMVs, briefings, and Disc 3's 24-bit opening movie.
- **44.1 kHz `ndsp` Audio & Hardware-Accurate SPU Reverb:**
  - 24-voice PS1 SPU ADPCM mixer with full ADSR/ADSR2 envelopes, hardware-accurate SPU reverb, and CD-XA streaming backed by 64 NDSP wavebufs (~185 ms cushion).
- **Asynchronous Core 1 CD Prefetch Cache:**
  - 4-slot × 32-sector (~300 KB) read-ahead ring cache on Core 1 eliminates SD card stalls during streaming and stage transitions.
- **DualShock Controls & Dual Memory Cards:**
  - Maps Circle Pad (`L3`), C-Stick (`R3`), D-Pad, face buttons, `L`/`R`, and `ZL`/`ZR`.
  - Full **Memory Card Slot 1 & Slot 2** support (`mgs1_mc1.mcr` / `mgs1_mc2.mcr`) and safe HOME menu exit.

---

## Controls

| New 3DS Input | PS1 Equivalent |
| :--- | :--- |
| **Circle Pad** | Left Analog Stick |
| **C-Stick** | Right Analog Stick |
| **D-Pad** | D-Pad |
| **A / B / X / Y** | Circle / Cross / Triangle / Square |
| **L / R** | L1 / R1 |
| **ZL / ZR** | L2 / R2 |
| **START / SELECT** | START / SELECT |
| **L + R** *(press together)* | Toggle bottom-screen FPS counter |
| **Bottom Screen `CTRL PORT`** | Swap Controller Port 1 / Port 2 (e.g., Psycho Mantis) |

---

## Required Discs & 3DS SD Card Layout

You need your own **MODE2/2352** `.bin` dumps of *Metal Gear Solid: Integral* (Disc 1, Disc 2, and optionally Disc 3 VR-Disc).

1. **For building:** Place your `.bin` files inside a `discs/` folder in the repository root (any filenames—the builder auto-detects Disc 1 `SLPM_862.47` and Disc 3 `SLPM_862.49` from the ISO header), **or** pick them directly in the GUI / CLI.
2. **On your 3DS SD card:** Copy the built `build-3ds/mgs1.3dsx` to `sdmc:/3ds/mgs1/mgs1.3dsx` (or install `build-3ds/mgs1.cia` with FBI) and place your disc images at:

```text
sdmc:/mgs1/disc1.bin
sdmc:/mgs1/disc2.bin
sdmc:/mgs1/disc3.bin   (optional VR-Disc)
```

*(Tip: `build.py --sd E:` or the GUI's **3DS SD Card** picker will copy both the homebrew binary and your disc `.bin` files to the right folders automatically!)*

Memory Card saves are stored automatically at `sdmc:/mgs1/mgs1_mc1.mcr` and `sdmc:/mgs1/mgs1_mc2.mcr`.

---

## Building from Source (3 Easy Options)

Choose whichever option is easiest for you:

### Option 1: Docker Build *(Easiest — Zero Toolchain Setup)*
No devkitPro, Python, or compiler installation required—only [Docker Desktop](https://www.docker.com/products/docker-desktop/) (or Docker Engine on Linux).

1. Drop your Disc 1 `.bin` (and optionally Disc 3 `.bin`) into the `discs/` folder.
2. Run the Docker wrapper:
   - **Windows:** Double-click `build-docker.bat` (or run `build-docker.bat --cia` to also build `.cia`)
   - **Linux / macOS:** Run `./build-docker.sh` (or `./build-docker.sh --cia`)
3. Find your finished `build-3ds/mgs1.3dsx` (and `build-3ds/mgs1.cia`)!

### Option 2: Graphical Builder *(Point & Click)*
Requires [devkitPro](https://devkitpro.org/) (`dkp-pacman -S 3ds-dev`) and Python 3.10+.

- **Windows:** Double-click `build-gui.bat`
- **Linux / macOS:** Run `python3 tools/build_gui.py`

Browse for your Disc 1 `.bin` (and optional Disc 3 `.bin`, Disc 2 `.bin`, and 3DS SD card drive), check whether you also want a `.cia`, and click **Build New 3DS Port**.

### Option 3: One-Command CLI
Requires [devkitPro](https://devkitpro.org/) (`dkp-pacman -S 3ds-dev`) and Python 3.10+ (plus `Pillow`, `bannertool`, and `makerom` only if using `--cia`).

1. Drop your `.bin` files into `discs/` (or pass them on the command line).
2. Run:
   - **Windows:** `build.bat` (or `python build.py --cia --sd E:`)
   - **Linux / macOS:** `./build.sh` (or `python3 build.py --cia`)

Useful flags for `build.py`:
- `--disc1 path/to/disc1.bin` / `--disc3 path/to/disc3.bin` — specify disc paths explicitly
- `--no-disc3` — build Disc 1+2 only even if Disc 3 is present
- `--cia` — also package `build-3ds/mgs1.cia`
- `--sd E:` — automatically copy `mgs1.3dsx` (and `.cia` + disc `.bin`s) to your 3DS SD card
- `--clean` — re-extract, re-lift, and clean rebuild from scratch

---

## Credits

- **PS1 Decompilation & Symbol Research:** [FoxdieTeam/mgs_reversing](https://github.com/FoxdieTeam/mgs_reversing) and its contributors (including MrSapps, GirianSeed, teopiaz, acarrascosaa-star, and the `mgs_reversing` community). Used strictly as a reverse-engineering reference (no `mgs_reversing` source code is compiled into or redistributed with this project) for:
  - Guest RAM symbol/address mappings, MTS task/thread structures, and PSYQ SDK / BIOS interrupt tables
  - `STAGE.DIR` overlay layout and `FS_*` CD-ROM loading architecture
  - Original subsystem behavior references (`libdg`, `movie`, `change`, `menu`, and stage post-FX) used to diagnose widescreen culling, HUD alignment, FMV DMA/MDEC timing, and Disc 1 ↔ Disc 2 swapping
- **MIPS Lifter, Runtime Shims, & New 3DS Port:** [CheeserLPC](https://github.com/CheeserLPC)

---

## Licenses

- **Original Game:** *Metal Gear Solid: Integral* © 1998, 1999 Konami Computer Entertainment Japan. No original game assets, binaries, or lifted game code are distributed in this repository.
- **Upstream Reference (`mgs_reversing`):** Referenced solely for symbols and behavior analysis above; `mgs_reversing` does not include a root license file and none of its source code is redistributed here.
- **Recompilation Tooling, Runtime Shims, & 3DS PAL Layer (`tools/`, `runtime/`, `platform/3ds/`):** Licensed under the **MIT License** ([LICENSE](LICENSE)) by CheeserLPC.
