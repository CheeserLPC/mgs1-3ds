#!/usr/bin/env python3
"""One-command builder for Metal Gear Solid: Integral (New 3DS Static Recompilation)."""

from __future__ import annotations

import argparse
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
TOOLS = ROOT / "tools"
sys.path.insert(0, str(TOOLS))
from extract_mgs import detect_disc_exe  # noqa: E402

DISC3_TEXT_START = "0x800147BC"
DISC3_TEXT_END = "0x8009AF90"
DISC3_OVL_LOAD_ADDR = "0x800C11A0"


def find_devkitpro() -> Path | None:
    env = os.environ.get("DEVKITPRO")
    candidates: list[Path] = []
    if env:
        candidates.append(Path(env))
    if os.name == "nt":
        candidates.append(Path("C:/devkitPro"))
    else:
        candidates.extend([Path("/opt/devkitpro"), Path("/usr/local/devkitpro")])
    for cand in candidates:
        if (cand / "devkitARM" / "bin").is_dir():
            return cand
    return None


def find_make(devkitpro: Path | None) -> str | None:
    found = shutil.which("make")
    if found:
        return found
    if os.name == "nt" and devkitpro:
        for rel in ("msys2/usr/bin/make.exe", "tools/bin/make.exe"):
            cand = devkitpro / rel
            if cand.exists():
                return str(cand)
    return None


def check_prereqs(want_cia: bool) -> tuple[Path, str]:
    missing: list[str] = []
    dkp = find_devkitpro()
    exe = ".exe" if os.name == "nt" else ""

    if not dkp:
        missing.append("devkitPro / devkitARM (install from https://devkitpro.org/ or use the Docker build)")
    else:
        required_bins = [
            dkp / "devkitARM" / "bin" / f"arm-none-eabi-gcc{exe}",
            dkp / "tools" / "bin" / f"3dsxtool{exe}",
            dkp / "tools" / "bin" / f"picasso{exe}",
            dkp / "tools" / "bin" / f"bin2s{exe}",
        ]
        for b in required_bins:
            if not b.exists():
                missing.append(f"Missing {b.name} (run: dkp-pacman -S 3ds-dev)")
        if not (dkp / "libctru" / "include" / "3ds.h").exists():
            missing.append("Missing libctru (run: dkp-pacman -S 3ds-dev)")
        if not (dkp / "libctru" / "include" / "citro3d.h").exists():
            missing.append("Missing citro3d (run: dkp-pacman -S 3ds-dev)")

    make_bin = find_make(dkp)
    if not make_bin:
        missing.append("Missing GNU make (on Windows, install via devkitPro MSYS2 or add make to PATH)")

    if want_cia:
        try:
            import PIL  # noqa: F401
        except ImportError:
            missing.append("Missing Pillow for --cia (run: pip install pillow)")
        for tool, env_var in (("bannertool", "BANNERTOOL"), ("makerom", "MAKEROM")):
            has_tool = bool(
                (os.environ.get(env_var) and Path(os.environ[env_var]).exists())
                or shutil.which(tool)
                or (dkp and (dkp / "tools" / "bin" / f"{tool}{exe}").exists())
            )
            if not has_tool:
                missing.append(f"Missing {tool} for --cia (add to PATH, $DEVKITPRO/tools/bin, or set {env_var})")

    if missing:
        print("\n[ERROR] Missing build prerequisites:", file=sys.stderr)
        for item in missing:
            print(f"  - {item}", file=sys.stderr)
        print(
            "\nTip: Want to skip installing devkitPro completely? Use the Docker build:\n"
            "  Windows: build-docker.bat\n"
            "  Linux/macOS: ./build-docker.sh",
            file=sys.stderr,
        )
        raise SystemExit(1)

    assert dkp is not None and make_bin is not None
    return dkp, make_bin


def discover_discs(explicit_paths: list[Path], disc1: Path | None, disc2: Path | None, disc3: Path | None) -> dict[int, Path]:
    found: dict[int, Path] = {}
    if disc1:
        found[1] = disc1.resolve()
    if disc2:
        found[2] = disc2.resolve()
    if disc3:
        found[3] = disc3.resolve()

    candidates: list[Path] = []
    for p in explicit_paths:
        if p.is_dir():
            candidates.extend(sorted(c for c in p.rglob("*") if c.is_file() and c.suffix.lower() == ".bin"))
        elif p.is_file():
            candidates.append(p)

    discs_dir = ROOT / "discs"
    if discs_dir.is_dir():
        candidates.extend(sorted(c for c in discs_dir.rglob("*") if c.is_file() and c.suffix.lower() == ".bin"))

    seen: set[Path] = set()
    exe_to_disc = {"SLPM_862.47": 1, "SLPM_862.48": 2, "SLPM_862.49": 3}
    for cand in candidates:
        rc = cand.resolve()
        if rc in seen:
            continue
        seen.add(rc)
        exe = detect_disc_exe(rc)
        if exe in exe_to_disc:
            dnum = exe_to_disc[exe]
            if dnum not in found:
                found[dnum] = rc
    return found


def run_step(title: str, cmd: list[str], env: dict[str, str] | None = None) -> None:
    print(f"\n==> {title}", flush=True)
    print("    " + " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=ROOT, env=env, check=True)


def copy_to_sd(sd_root: Path, discs: dict[int, Path], built_cia: bool) -> None:
    print(f"\n==> Copying files to SD card ({sd_root})", flush=True)
    app_dir = sd_root / "3ds" / "mgs1"
    app_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(ROOT / "build-3ds" / "mgs1.3dsx", app_dir / "mgs1.3dsx")
    print(f"    Copied -> {app_dir / 'mgs1.3dsx'}")

    if built_cia and (ROOT / "build-3ds" / "mgs1.cia").exists():
        cia_dir = sd_root / "cias"
        cia_dir.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / "build-3ds" / "mgs1.cia", cia_dir / "mgs1.cia")
        print(f"    Copied -> {cia_dir / 'mgs1.cia'}")

    mgs_dir = sd_root / "mgs1"
    mgs_dir.mkdir(parents=True, exist_ok=True)
    for dnum in (1, 2, 3):
        if dnum in discs:
            dst = mgs_dir / f"disc{dnum}.bin"
            if dst.exists() and dst.stat().st_size == discs[dnum].stat().st_size:
                print(f"    Already up to date -> {dst}")
            else:
                print(f"    Copying Disc {dnum} -> {dst} (this may take a moment)...", flush=True)
                shutil.copy2(discs[dnum], dst)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="One-command builder for Metal Gear Solid: Integral (New 3DS).",
    )
    parser.add_argument(
        "discs",
        nargs="*",
        type=Path,
        help="Optional .bin files or folders containing MGS1 Integral disc dumps (auto-detected if placed in discs/)",
    )
    parser.add_argument("--disc1", type=Path, default=None, help="Path to Disc 1 .bin (SLPM_862.47)")
    parser.add_argument("--disc2", type=Path, default=None, help="Path to Disc 2 .bin (SLPM_862.48, only used with --sd)")
    parser.add_argument("--disc3", type=Path, default=None, help="Path to Disc 3 VR-Disc .bin (SLPM_862.49, optional)")
    parser.add_argument("--no-disc3", action="store_true", help="Build Disc 1+2 only even if Disc 3 is present")
    parser.add_argument("--cia", action="store_true", help="Also package build-3ds/mgs1.cia")
    parser.add_argument("--sd", type=Path, default=None, help="Copy built .3dsx (and disc .bin files) to a 3DS SD card path/drive")
    parser.add_argument("--clean", action="store_true", help="Re-extract, re-lift, and clean rebuild from scratch")
    parser.add_argument("-j", "--jobs", type=int, default=max(1, os.cpu_count() or 4), help="Parallel make jobs")
    args = parser.parse_args()

    print("============================================================")
    print("  Metal Gear Solid: Integral — New 3DS Builder")
    print(f"  Host: {platform.system()} ({platform.machine()}), Python {platform.python_version()}")
    print("============================================================", flush=True)

    dkp, make_bin = check_prereqs(args.cia)
    discs = discover_discs(args.discs, args.disc1, args.disc2, args.disc3)

    d1_exe = ROOT / "assets" / "disc1" / "SLPM_862.47"
    d1_ovl_json = ROOT / "assets" / "disc1" / "overlays" / "overlays.json"
    d1_recomp = ROOT / "src" / "recomp" / "recomp_funcs.h"
    d1_ovl_reg = ROOT / "src" / "recomp" / "overlays" / "overlay_registry.c"

    d3_exe = ROOT / "assets" / "disc3" / "SLPM_862.49"
    d3_ovl_json = ROOT / "assets" / "disc3" / "overlays" / "overlays.json"
    d3_recomp = ROOT / "src" / "recomp_disc3" / "vr_recomp_funcs.h"
    d3_ovl_reg = ROOT / "src" / "recomp_disc3" / "overlays" / "vr_overlay_registry.c"

    if 1 not in discs and not (d1_exe.exists() and d1_ovl_json.exists()):
        print(
            "\n[ERROR] Disc 1 (SLPM_862.47) .bin image not found!\n"
            "  Place your Metal Gear Solid: Integral Disc 1 MODE2/2352 .bin inside the 'discs/' folder\n"
            "  (or pass it with --disc1 path/to/disc1.bin) and run again.",
            file=sys.stderr,
        )
        return 1

    want_disc3 = (not args.no_disc3) and (3 in discs or (d3_exe.exists() and d3_ovl_json.exists()))

    print("\nDetected discs:")
    print(f"  Disc 1 (Main): {discs[1] if 1 in discs else '(using existing assets/disc1)'}")
    if 2 in discs:
        print(f"  Disc 2 (Main): {discs[2]}")
    if want_disc3:
        print(f"  Disc 3 (VR):   {discs[3] if 3 in discs else '(using existing assets/disc3)'}")
    else:
        print("  Disc 3 (VR):   not included (building Disc 1+2 only)")

    py = sys.executable

    if args.clean:
        print("\n==> Cleaning previous build artifacts", flush=True)
        shutil.rmtree(ROOT / "build-3ds", ignore_errors=True)

    # 1. Disc 1 extract & lift
    if args.clean or not d1_exe.exists():
        run_step(
            "Extracting Disc 1 executable (SLPM_862.47)",
            [py, str(TOOLS / "extract_mgs.py"), "--bin", str(discs[1]), "--out", "assets/disc1"],
        )
    if args.clean or not d1_ovl_json.exists():
        cmd = [py, str(TOOLS / "extract_overlays.py"), "--bin", str(discs[1]), "--stage-dir", "assets/disc1/STAGE.DIR", "--out", "assets/disc1/overlays"]
        if args.clean:
            cmd.append("--force")
        run_step("Extracting Disc 1 stage overlays (92 stages)", cmd)
    if args.clean or not d1_recomp.exists():
        run_step(
            "Lifting Disc 1 MIPS executable to C",
            [py, str(TOOLS / "lift_mgs.py"), "--exe", "assets/disc1/SLPM_862.47", "--out", "src/recomp"],
        )
    if args.clean or not d1_ovl_reg.exists():
        run_step(
            "Lifting Disc 1 stage overlays to C (with deduplication)",
            [py, str(TOOLS / "lift_overlays.py"), "--overlays-dir", "assets/disc1/overlays", "--out", "src/recomp/overlays"],
        )

    # 2. Optional Disc 3 (VR-Disc) extract & lift
    if want_disc3:
        if args.clean or not d3_exe.exists():
            run_step(
                "Extracting Disc 3 VR executable (SLPM_862.49)",
                [py, str(TOOLS / "extract_mgs.py"), "--bin", str(discs[3]), "--out", "assets/disc3", "--exe", "SLPM_862.49"],
            )
        if args.clean or not d3_ovl_json.exists():
            cmd = [py, str(TOOLS / "extract_overlays.py"), "--bin", str(discs[3]), "--stage-dir", "assets/disc3/STAGE.DIR", "--out", "assets/disc3/overlays"]
            if args.clean:
                cmd.append("--force")
            run_step("Extracting Disc 3 VR stage overlays (104 stages)", cmd)
        if args.clean or not d3_recomp.exists():
            run_step(
                "Lifting Disc 3 VR MIPS executable to C",
                [
                    py, str(TOOLS / "lift_mgs.py"),
                    "--exe", "assets/disc3/SLPM_862.49",
                    "--out", "src/recomp_disc3",
                    "--text-start", DISC3_TEXT_START,
                    "--text-end", DISC3_TEXT_END,
                    "--prefix", "vr_",
                ],
            )
        if args.clean or not d3_ovl_reg.exists():
            run_step(
                "Lifting Disc 3 VR overlays to C (with deduplication)",
                [
                    py, str(TOOLS / "lift_overlays.py"),
                    "--overlays-dir", "assets/disc3/overlays",
                    "--out", "src/recomp_disc3/overlays",
                    "--load-addr", DISC3_OVL_LOAD_ADDR,
                    "--prefix", "vr_",
                ],
            )

    # 3. Apply 3DS widescreen, HUD, and runtime patches
    run_step("Applying 3DS Hor+ widescreen, HUD, and runtime patches", [py, str(TOOLS / "patch_widescreen.py")])

    # 4. Compile .elf and .3dsx
    make_env = os.environ.copy()
    make_env["DEVKITPRO"] = dkp.as_posix()
    run_step(
        f"Compiling New 3DS binary ({'Disc 1+2+3 Unified' if want_disc3 else 'Disc 1+2'})",
        [
            make_bin,
            "-C", "platform/3ds",
            f"-j{args.jobs}",
            f"DEVKITPRO={dkp.as_posix()}",
            f"WITH_DISC3={'1' if want_disc3 else '0'}",
        ],
        env=make_env,
    )

    # 5. Optional .cia packaging
    if args.cia:
        run_step("Packaging build-3ds/mgs1.cia", [py, str(TOOLS / "make_cia.py")], env=make_env)

    # 6. Optional SD card copy
    if args.sd:
        copy_to_sd(args.sd, discs, args.cia)

    out_3dsx = ROOT / "build-3ds" / "mgs1.3dsx"
    size_mb = out_3dsx.stat().st_size / (1024 * 1024)
    print("\n============================================================")
    print("  BUILD SUCCEEDED!")
    print(f"  .3dsx: {out_3dsx} ({size_mb:.2f} MB)")
    if args.cia and (ROOT / "build-3ds" / "mgs1.cia").exists():
        cia_mb = (ROOT / "build-3ds" / "mgs1.cia").stat().st_size / (1024 * 1024)
        print(f"  .cia:  {ROOT / 'build-3ds' / 'mgs1.cia'} ({cia_mb:.2f} MB)")
    print("============================================================")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
