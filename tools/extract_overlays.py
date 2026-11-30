#!/usr/bin/env python3
"""Extract MGS/STAGE.DIR from disc1 MODE2/2352 BIN and parse stage overlay binaries."""

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

# Reuse ISO9660 + MODE2/2352 helpers from extract_mgs.py
sys.path.insert(0, str(Path(__file__).resolve().parent))
from extract_mgs import find_bin_file, read_extent, read_sector, walk_iso_tree

FS_SECTOR_SIZE = 2048


def extract_stage_dir(bin_path: Path, stage_dir_path: Path, force: bool = False) -> bytes:
    if stage_dir_path.exists() and not force:
        return stage_dir_path.read_bytes()

    with open(bin_path, "rb") as f:
        pvd = read_sector(f, 16)
        if pvd[0] != 1 or pvd[1:6] != b"CD001":
            raise ValueError(f"Invalid ISO9660 PVD at LBA 16 in {bin_path}")
        root_rec = pvd[156:190]
        root_lba = struct.unpack_from("<I", root_rec, 2)[0]
        root_size = struct.unpack_from("<I", root_rec, 10)[0]
        entries = walk_iso_tree(f, root_lba, root_size)

        match = next(
            (e for e in entries if not e["is_dir"] and e["path"].upper() == "MGS/STAGE.DIR"),
            None,
        )
        if match is None:
            match = next(
                (e for e in entries if not e["is_dir"] and e["name"].upper() == "STAGE.DIR"),
                None,
            )
        if match is None:
            raise FileNotFoundError("MGS/STAGE.DIR not found in disc1 ISO9660 tree")

        print(f"Extracting {match['path']} (LBA={match['lba']}, size={match['size']} bytes)...")
        data = read_extent(f, match["lba"], match["size"])
        stage_dir_path.parent.mkdir(parents=True, exist_ok=True)
        stage_dir_path.write_bytes(data)
        return data


def parse_stage_dir(stage_dir: bytes) -> list[dict]:
    table_size = struct.unpack_from("<I", stage_dir, 0)[0]
    if table_size % 12 != 0 or 4 + table_size > len(stage_dir):
        raise ValueError(f"Invalid STAGE.DIR table_size={table_size}")

    num_stages = table_size // 12
    stages = []
    for i in range(num_stages):
        raw_name, sec_offset = struct.unpack_from("<8si", stage_dir, 4 + i * 12)
        name = raw_name.split(b"\x00", 1)[0].decode("ascii", errors="replace").strip()
        stages.append({"name": name, "sector_offset": sec_offset})
    return stages


def extract_stage_overlays(stage_dir: bytes, out_dir: Path) -> list[dict]:
    out_dir.mkdir(parents=True, exist_ok=True)
    stages = parse_stage_dir(stage_dir)
    manifest = []

    for st in stages:
        name = st["name"]
        base_off = st["sector_offset"] * FS_SECTOR_SIZE
        if base_off + 4 > len(stage_dir):
            continue

        version, pad, total_sectors = struct.unpack_from("<BBH", stage_dir, base_off)
        header_sectors = version if version > 0 else 1

        # Parse DATACNF_TAG array starting at base_off + 4
        tags = []
        pos = base_off + 4
        while pos + 8 <= len(stage_dir):
            tag_id, mode_b, ext_b, tag_size = struct.unpack_from("<HBBi", stage_dir, pos)
            pos += 8
            if mode_b == 0:
                break
            tags.append({
                "id": tag_id,
                "mode": chr(mode_b),
                "ext": chr(ext_b),
                "size": tag_size,
            })

        # Files follow the header sectors in sector-aligned blocks
        cur_sec_off = base_off + header_sectors * FS_SECTOR_SIZE
        overlay_info = None

        for tag in tags:
            tag_size = tag["size"]
            aligned_size = ((tag_size + FS_SECTOR_SIZE - 1) // FS_SECTOR_SIZE) * FS_SECTOR_SIZE
            if tag["mode"] == "s" and tag["ext"] == "b":
                if cur_sec_off + tag_size > len(stage_dir):
                    raise EOFError(f"Stage {name}: overlay truncated at {cur_sec_off:#x}")
                ovl_bytes = stage_dir[cur_sec_off : cur_sec_off + tag_size]
                ovl_path = out_dir / f"{name}.bin"
                ovl_path.write_bytes(ovl_bytes)

                # Inspect first CHARA entry { class_id, func_ptr }
                first_id, first_func = (0, 0)
                if len(ovl_bytes) >= 8:
                    first_id, first_func = struct.unpack_from("<II", ovl_bytes, 0)

                overlay_info = {
                    "stage": name,
                    "file": ovl_path.name,
                    "size": tag_size,
                    "sha256": hashlib.sha256(ovl_bytes).hexdigest(),
                    "crc32": f"0x{__import__('zlib').crc32(ovl_bytes) & 0xFFFFFFFF:08X}",
                    "tag_id": tag["id"],
                    "first_chara_id": f"0x{first_id:04X}",
                    "first_func": f"0x{first_func:08X}",
                }
                manifest.append(overlay_info)
                break
            cur_sec_off += aligned_size

    manifest_path = out_dir / "overlays.json"
    manifest_path.write_text(json.dumps({"count": len(manifest), "overlays": manifest}, indent=2) + "\n", encoding="utf-8")
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser(description="Extract STAGE.DIR and stage overlays from disc1.")
    parser.add_argument("--bin", type=Path, default=None, help="Path to disc1 .bin file")
    parser.add_argument("--stage-dir", type=Path, default=Path("assets/disc1/STAGE.DIR"))
    parser.add_argument("--out", type=Path, default=Path("assets/disc1/overlays"))
    parser.add_argument("--force", action="store_true", help="Re-extract STAGE.DIR even if present")
    args = parser.parse_args()

    bin_path = args.bin if args.bin else find_bin_file(Path("discs/disc1"))
    stage_dir_bytes = extract_stage_dir(bin_path, args.stage_dir, force=args.force)
    print(f"STAGE.DIR size: {len(stage_dir_bytes)} bytes")

    manifest = extract_stage_overlays(stage_dir_bytes, args.out)
    print(f"Extracted {len(manifest)} stage overlays to {args.out}:")
    for m in manifest[:15]:
        print(f"  {m['stage']:10s} size={m['size']:7d}  first_func={m['first_func']}  crc32={m['crc32']}")
    if len(manifest) > 15:
        print(f"  ... ({len(manifest) - 15} more; see {args.out / 'overlays.json'})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
