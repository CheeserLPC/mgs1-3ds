#!/usr/bin/env python3
"""Package build-3ds/mgs1.elf into build-3ds/mgs1.cia using bannertool and makerom."""
import os
import shutil
import subprocess
import sys
import wave
from pathlib import Path
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[1]
ELF = ROOT / "build-3ds" / "mgs1.elf"
RSF = ROOT / "platform" / "3ds" / "mgs1.rsf"
ART_DIR = ROOT / "build-3ds" / "cia_art"
OUT_CIA = ROOT / "build-3ds" / "mgs1.cia"


def find_tool(name: str, env_var: str) -> Path:
    env_path = os.environ.get(env_var)
    if env_path:
        p = Path(env_path)
        if p.exists():
            return p

    found = shutil.which(name)
    if found:
        return Path(found)

    devkitpro = os.environ.get("DEVKITPRO")
    if devkitpro:
        for ext in (".exe", ""):
            candidate = Path(devkitpro) / "tools" / "bin" / f"{name}{ext}"
            if candidate.exists():
                return candidate

    raise FileNotFoundError(
        f"Could not find {name}. Add it to PATH or set {env_var}=/path/to/{name}."
    )


def generate_art(out_dir: Path):
    out_dir.mkdir(parents=True, exist_ok=True)
    icon_png = out_dir / "icon.png"
    banner_png = out_dir / "banner.png"
    banner_wav = out_dir / "banner.wav"

    # Minimal Shadow Moses / Foxhound tactical 48x48 icon
    im = Image.new("RGBA", (48, 48), (10, 14, 18, 255))
    d = ImageDraw.Draw(im)
    d.rectangle([2, 2, 45, 45], outline=(70, 175, 130, 255), width=2)
    d.line([(24, 6), (24, 41)], fill=(35, 95, 75, 255), width=1)
    d.line([(6, 24), (41, 24)], fill=(35, 95, 75, 255), width=1)
    d.text((10, 18), "MGS1", fill=(230, 245, 238, 255))
    im.save(icon_png)

    # 256x128 HOME Menu banner
    b = Image.new("RGBA", (256, 128), (10, 14, 18, 255))
    bd = ImageDraw.Draw(b)
    bd.rectangle([6, 6, 249, 121], outline=(70, 175, 130, 255), width=2)
    bd.line([(128, 12), (128, 115)], fill=(30, 80, 62, 255), width=1)
    bd.line([(14, 64), (241, 64)], fill=(30, 80, 62, 255), width=1)
    bd.text((52, 46), "METAL GEAR SOLID INTEGRAL", fill=(235, 245, 240, 255))
    bd.text((64, 72), "New 3DS Recompilation", fill=(150, 210, 185, 255))
    b.save(banner_png)

    root_wav = ROOT / "banner.wav"
    if root_wav.exists():
        banner_wav = root_wav
    else:
        # 0.5s silent 16-bit stereo WAV
        with wave.open(str(banner_wav), "wb") as w:
            w.setnchannels(2)
            w.setsampwidth(2)
            w.setframerate(32730)
            w.writeframes(bytes(4 * (32730 // 2)))

    return icon_png, banner_png, banner_wav


def main():
    if not ELF.exists():
        print(f"Missing {ELF}; run make -C platform/3ds first.", file=sys.stderr)
        sys.exit(1)

    bannertool = find_tool("bannertool", "BANNERTOOL")
    makerom = find_tool("makerom", "MAKEROM")

    icon_png, banner_png, banner_wav = generate_art(ART_DIR)
    icon_icn = ART_DIR / "icon.icn"
    banner_bnr = ART_DIR / "banner.bnr"

    subprocess.run(
        [str(bannertool), "makebanner", "-i", str(banner_png), "-a", str(banner_wav), "-o", str(banner_bnr)],
        check=True,
    )
    subprocess.run(
        [
            str(bannertool),
            "makesmdh",
            "-s",
            "Metal Gear Solid",
            "-l",
            "Metal Gear Solid: Integral (New 3DS)",
            "-p",
            "CheeserLPC",
            "-i",
            str(icon_png),
            "-o",
            str(icon_icn),
        ],
        check=True,
    )

    tmp_cia = OUT_CIA.with_suffix(".cia.tmp")
    subprocess.run(
        [
            str(makerom),
            "-f",
            "cia",
            "-o",
            str(tmp_cia),
            "-elf",
            str(ELF),
            "-rsf",
            str(RSF),
            "-icon",
            str(icon_icn),
            "-banner",
            str(banner_bnr),
        ],
        check=True,
    )
    tmp_cia.replace(OUT_CIA)
    print(f"Created {OUT_CIA} ({OUT_CIA.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
