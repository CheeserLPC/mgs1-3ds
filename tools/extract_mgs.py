#!/usr/bin/env python3
"""Extract SLPM_862.47 and disc1 root directory metadata from MODE2/2352 BIN."""

import argparse
import hashlib
import json
import os
import struct
import sys
from pathlib import Path

SECTOR_SIZE = 2352
USER_DATA_OFFSET = 24
USER_DATA_SIZE = 2048
EXPECTED_SHA256 = "4b8252b65953a02021486406cfcdca1c7670d1d1a8f3cf6e750ef6e360dc3a2f"
EXPECTED_SHA256_MAP = {
    "SLPM_862.47": "4b8252b65953a02021486406cfcdca1c7670d1d1a8f3cf6e750ef6e360dc3a2f",
    "SLPM_862.49": "c370f8e41ec8fb78238bfe2ddbfc25a6d37ec8f0972c86ebfde075ecd4ee8dca",
}


def read_sector(f, lba: int) -> bytes:
    f.seek(lba * SECTOR_SIZE + USER_DATA_OFFSET)
    data = f.read(USER_DATA_SIZE)
    if len(data) != USER_DATA_SIZE:
        raise EOFError(f"Short read at LBA {lba}")
    return data


def read_extent(f, lba: int, size: int) -> bytes:
    chunks = []
    remaining = size
    cur_lba = lba
    while remaining > 0:
        sec = read_sector(f, cur_lba)
        take = min(remaining, USER_DATA_SIZE)
        chunks.append(sec[:take])
        remaining -= take
        cur_lba += 1
    return b"".join(chunks)


def parse_dir_entries(data: bytes) -> list[dict]:
    entries = []
    offset = 0
    while offset < len(data):
        rec_len = data[offset]
        if rec_len == 0:
            # Advance to next 2048-byte sector boundary
            next_sec = ((offset // USER_DATA_SIZE) + 1) * USER_DATA_SIZE
            if next_sec >= len(data):
                break
            offset = next_sec
            continue
        rec = data[offset : offset + rec_len]
        lba = struct.unpack_from("<I", rec, 2)[0]
        size = struct.unpack_from("<I", rec, 10)[0]
        flags = rec[25]
        name_len = rec[32]
        raw_name = rec[33 : 33 + name_len]
        if raw_name == b"\x00":
            name = "."
        elif raw_name == b"\x01":
            name = ".."
        else:
            name = raw_name.decode("ascii", errors="replace").split(";")[0]
        entries.append(
            {
                "name": name,
                "lba": lba,
                "size": size,
                "is_dir": bool(flags & 0x02),
                "flags": flags,
            }
        )
        offset += rec_len
    return entries


def find_bin_file(disc_dir: Path) -> Path:
    bins = sorted(disc_dir.glob("*.bin"))
    if not bins:
        raise FileNotFoundError(f"No .bin file found in {disc_dir}")
    return bins[0]


def walk_iso_tree(f, lba: int, size: int, prefix: str = "") -> list[dict]:
    data = read_extent(f, lba, size)
    entries = parse_dir_entries(data)
    all_entries = []
    for e in entries:
        if e["name"] in (".", ".."):
            continue
        rel_path = f"{prefix}/{e['name']}" if prefix else e["name"]
        entry = {**e, "path": rel_path}
        all_entries.append(entry)
        if e["is_dir"]:
            all_entries.extend(walk_iso_tree(f, e["lba"], e["size"], rel_path))
    return all_entries


def detect_disc_exe(bin_path: Path) -> str | None:
    """Inspect an ISO9660 MODE2/2352 .bin and return its SLPM_862.47/.48/.49 executable name."""
    try:
        with open(bin_path, "rb") as f:
            pvd = read_sector(f, 16)
            if pvd[0] != 1 or pvd[1:6] != b"CD001":
                return None
            root_rec = pvd[156:190]
            root_lba = struct.unpack_from("<I", root_rec, 2)[0]
            root_size = struct.unpack_from("<I", root_rec, 10)[0]
            entries = parse_dir_entries(read_extent(f, root_lba, root_size))
            for e in entries:
                if not e["is_dir"]:
                    up = e["name"].upper()
                    if up in ("SLPM_862.47", "SLPM_862.48", "SLPM_862.49"):
                        return up
    except OSError:
        return None
    except EOFError:
        return None
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="Extract MGS1 Integral executable and metadata.")
    parser.add_argument("--bin", type=Path, default=None, help="Path to disc .bin file")
    parser.add_argument("--out", type=Path, default=Path("assets/disc1"), help="Output directory")
    parser.add_argument(
        "--exe",
        type=str,
        default=None,
        help="Executable name to extract (auto-detected between SLPM_862.47 and SLPM_862.49 if omitted)",
    )
    args = parser.parse_args()

    bin_path = args.bin if args.bin else find_bin_file(Path("discs/disc1"))
    out_dir: Path = args.out
    out_dir.mkdir(parents=True, exist_ok=True)

    with open(bin_path, "rb") as f:
        pvd = read_sector(f, 16)
        if pvd[0] != 1 or pvd[1:6] != b"CD001":
            raise ValueError(f"Invalid ISO9660 PVD at LBA 16 in {bin_path}")

        volume_id = pvd[40:72].decode("ascii", errors="replace").strip()
        root_rec = pvd[156:190]
        root_lba = struct.unpack_from("<I", root_rec, 2)[0]
        root_size = struct.unpack_from("<I", root_rec, 10)[0]

        entries = walk_iso_tree(f, root_lba, root_size)

        exe_name = args.exe.upper() if args.exe else None
        if exe_name is None:
            for cand in ("SLPM_862.47", "SLPM_862.49"):
                if any(not e["is_dir"] and e["name"].upper() == cand for e in entries):
                    exe_name = cand
                    break
        if exe_name is None:
            exe_name = "SLPM_862.47"

        print(f"BIN: {bin_path}")
        print(f"Volume ID: {volume_id}")
        print(f"ISO9660 directory tree ({len(entries)} entries):")
        for e in entries:
            kind = "<DIR>" if e["is_dir"] else "FILE "
            print(f"  {kind} {e['path']:32s} LBA={e['lba']:6d}  size={e['size']:10d}")

        extracted = {}
        for target in (exe_name, "SYSTEM.CNF"):
            match = next((e for e in entries if not e["is_dir"] and e["name"].upper() == target), None)
            if match is None:
                print(f"WARNING: {target} not found on disc", file=sys.stderr)
                continue
            blob = read_extent(f, match["lba"], match["size"])
            dest = out_dir / match["name"]
            dest.write_bytes(blob)
            sha256 = hashlib.sha256(blob).hexdigest()
            extracted[match["name"]] = {
                "path": match["path"],
                "size": len(blob),
                "sha256": sha256,
                "lba": match["lba"],
            }
            print(f"Extracted {dest} ({len(blob)} bytes, SHA-256={sha256})")

    meta = {
        "bin_file": str(bin_path),
        "volume_id": volume_id,
        "root_lba": root_lba,
        "root_size": root_size,
        "entries": entries,
        "extracted": extracted,
    }
    meta_path = out_dir / "disc_info.json"
    meta_path.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")

    slpm = extracted.get(exe_name)
    if not slpm:
        print(f"ERROR: {exe_name} was not extracted!", file=sys.stderr)
        return 1
    expected = EXPECTED_SHA256_MAP.get(exe_name)
    if expected and slpm["sha256"] != expected:
        print(
            f"ERROR: {exe_name} SHA-256 mismatch!\n"
            f"  got:      {slpm['sha256']}\n"
            f"  expected: {expected}",
            file=sys.stderr,
        )
        return 1
    print(f"SHA-256 verification PASSED ({exe_name}).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
