# Metal Gear Solid: Integral — New 3DS Static Recompilation

> **Status: Beta (100% Completable)** — This is a native static recompilation of the PlayStation 1 game *Metal Gear Solid: Integral* (`SLPM_862.47`) running on the **New Nintendo 3DS**. The game is **100% completable from start to finish** on New 3DS hardware—including all stages, boss fights, FMV cutscenes, Codec calls, automatic Disc 1 → Disc 2 switching, controller port swapping, and Memory Card saves—with no crashes, hangs, major stutters, or major bugs, though **some minor bugs may still occur**.

**No copyrighted game assets, prebuilt binaries, or lifted game C sources are included** in this repository—you must extract and lift from your own *legally obtained* disc dump of *Metal Gear Solid: Integral* to build the `.3dsx` / `.cia`.

---

## Features

- **Native New 3DS Static Recompilation (804 MHz):** Lifts MIPS R3000A machine code (`SLPM_862.47`) and all 92 `STAGE.DIR` stage/boss/cutscene overlays directly to C, compiled natively for ARM11 MPCore with `osSetSpeedupEnable(true)` and Core 1 enabled (`APT_SetAppCpuTimeLimit(30)`).
- **Pre-Boot Disc Selector & Automatic Disc Switching:**
  - Pre-boot Disc 1 / Disc 2 / Disc 3 (VR) selector on the bottom screen with D-Pad/touch selection and an automatic boot countdown.
  - Seamless **automatic Disc 1 ↔ Disc 2 switching** when prompted in-game (`INSERT DISC 2`), handling virtual shell-open/close and CD table resets automatically.
- **Hor+ 5:3 Widescreen (`400×240`) 3D, Sights & HUD Alignment:**
  - Expands horizontal 3D projection to native 400×240 (`-40..360`) and vertically frames MGS1's 224-line active display (`-8..232`).
  - Widens 3D frustum culling bounds across engine routines (`DG_Bound`) and `FogBoundChanl` stage overlays (`-320..320`) to eliminate widescreen pop-in.
  - Extends the PSG1 sniper scope mask, fullscreen fades, vision darkening, NVG/thermal tints, and cutscene letterbox bars cleanly across the full 5:3 width.
  - Aligns corner HUD elements (Life bar, Boss health bar, Radar, Equip, Weapon) cleanly to the widescreen margins.
- **Hardware-Accelerated PICA200 Rendering (`citro3d`):**
  - Translates PS1 `GP0`/`GP1` packets and DMA2 LIFO Ordering Tables into `citro3d` draw batches.
  - 1 MB shadow VRAM with optimized 4-bit/8-bit CLUT & 15-bit direct RGBA5551 texture/palette caching, 8×8 Morton swizzling, per-batch hardware scissoring (radar map & UI viewports), and pixel-accurate 2D UV mapping.
  - GPU framebuffer post-FX support (softened depth-of-field blur, stealth camo, and screen feedback effects) and deferred `C3D_FrameBegin(C3D_FRAME_NONBLOCK)` submission for smooth frame pacing.
- **Full PS1 STR/MDEC FMV Playback:** Hardware-accurate IRQ3 DMA0/DMA1 MDEC decoding with fixed-point AAN IDCT, 2x CD STR pacing, and dirty-band VRAM blitting for smooth in-game FMVs, briefings, and cutscenes.
- **44.1 kHz `ndsp` Audio & Hardware-Accurate SPU Reverb:** 24-voice PS1 SPU ADPCM mixer with full ADSR/ADSR2 envelope handling, hardware-accurate PS1 SPU reverb, and CD-XA streaming backed by 64 NDSP wavebufs (~185 ms cushion) and BIOS IRQ/critical-section synchronization.
- **Asynchronous Core 1 CD Prefetch Cache:** 4-slot × 32-sector (~300 KB) read-ahead ring cache on Core 1 eliminates synchronous SD card stalls during streaming and stage transitions.
- **DualShock Analog, Controller Port Swapping & Dual Memory Cards:**
  - Maps Circle Pad (`L3`), C-Stick (`R3`), D-Pad, face buttons, `L`/`R`, and `ZL`/`ZR`.
  - Bottom-screen **`P1` / `P2` touch toggle** for instant Controller Port 1 ↔ Port 2 swapping (e.g., Psycho Mantis).
  - Full **Memory Card Slot 1 & Slot 2** support (`mgs1_mc1.mcr` / `mgs1_mc2.mcr`) with save/load UI row snapshots, safe HOME menu exit, and a toggleable bottom-screen FPS counter (`L + R`).

---

## Planned Features

- **Texture Wobbling Fixes (Sub-Pixel GTE Precision):** Higher-precision vertex projection to eliminate PlayStation 1 integer-coordinate polygon jitter and affine texture warping.
- **Stereoscopic 3D:** Dual-eye 3D rendering (`800×240`) utilizing the New 3DS 3D slider.
- **Bottom-Screen Radar:** Dedicated bottom-screen tactical radar display.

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
| **Bottom Screen `P1` / `P2`** | Swap Controller Port 1 / Port 2 (e.g., Psycho Mantis) |

---

## Required Disc Setup & SD Card Layout

You must supply your own **MODE2/2352** `.bin` dumps of *Metal Gear Solid: Integral* (Disc 1, Disc 2, and optionally Disc 3 VR Disc).

### 1. Place Disc 1 for Extraction & Lifting
Create `discs/disc1/` in the repository root and place your Disc 1 `.bin` image inside it:

```text
discs/disc1/<your_mgs_integral_disc1>.bin
```

*(Note: `extract_mgs.py` checks `SLPM_862.47` against SHA-256 `4b8252b65953a02021486406cfcdca1c7670d1d1a8f3cf6e750ef6e360dc3a2f`.)*

### 2. Copy Disc Images to Your 3DS SD Card
At runtime, the 3DS port reads disc sectors directly from your SD card. Copy your `.bin` dumps to:

```text
sdmc:/mgs1/disc1.bin
sdmc:/mgs1/disc2.bin
sdmc:/mgs1/disc3.bin   (optional VR Disc)
```

Memory Card Slot 1 and Slot 2 saves are automatically stored at:

```text
sdmc:/mgs1/mgs1_mc1.mcr
sdmc:/mgs1/mgs1_mc2.mcr
```

---

## Building from Source (`.3dsx` and `.cia`)

### Prerequisites
- [devkitPro](https://devkitpro.org/) with `devkitARM`, `libctru`, `citro3d`, `picasso`, `bin2s`, and `3dsxtool`
- Python 3.10+
- For `.cia` packaging only: `Pillow` (`pip install pillow`), `bannertool`, and `makerom` (either on `PATH`, in `$DEVKITPRO/tools/bin`, or pointed to via `BANNERTOOL` / `MAKEROM` environment variables)

### Build Steps

1. **Extract the executable and stage overlays from your Disc 1 `.bin`:**
   ```bash
   python tools/extract_mgs.py
   python tools/extract_overlays.py
   ```
   This extracts `assets/disc1/SLPM_862.47` and all 92 stage overlays into `assets/disc1/overlays/`.

2. **Lift the MIPS R3000A executable and overlays to C:**
   ```bash
   python tools/lift_mgs.py
   python tools/lift_overlays.py
   ```
   This generates the recompiled C sources under `src/recomp/`.

3. **Apply the 3DS Hor+ widescreen, corner HUD, and runtime stability patches:**
   ```bash
   python tools/patch_widescreen.py
   ```

4. **Compile the `.elf` and `.3dsx`:**
   ```bash
   make -C platform/3ds -j8
   ```
   Outputs:
   - `build-3ds/mgs1.elf`
   - `build-3ds/mgs1.3dsx`

5. **Package the `.cia`** *(optional)*:
   ```bash
   python tools/make_cia.py
   ```
   Output:
   - `build-3ds/mgs1.cia`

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
