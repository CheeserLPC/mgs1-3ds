#!/usr/bin/env python3
"""Apply 3DS widescreen culling, corner HUD alignment, and runtime fixes to lifted C sources."""

import argparse
import re
from pathlib import Path

FOG_OVERLAYS = [
    "ovl_s11c.c",
    "ovl_s12a.c",
    "ovl_s12b.c",
    "ovl_s12c.c",
    "ovl_s14e.c",
    "ovl_s19b.c",
    "ovl_s19br.c",
]


def replace_exact(text: str, old: str, new: str, label: str) -> tuple[str, str]:
    if new in text:
        return text, f"{label}: already patched"
    if old not in text:
        raise RuntimeError(f"{label}: expected pattern not found")
    return text.replace(old, new, 1), f"{label}: patched"


def widen_frustum_block(text: str, reg: str) -> str:
    """Widen standard 320x224 (or prior -200/160) signed PS1 frustum checks to [-320..320] x [-220..220]."""
    repls = {
        f"(int32_t)cpu->r[{reg}] < (-160)": f"(int32_t)cpu->r[{reg}] < (-320)",
        f"(int32_t)cpu->r[{reg}] < 161": f"(int32_t)cpu->r[{reg}] < 321",
        f"(int32_t)cpu->r[{reg}] < (-200)": f"(int32_t)cpu->r[{reg}] < (-320)",
        f"(int32_t)cpu->r[{reg}] < 201": f"(int32_t)cpu->r[{reg}] < 321",
        f"(int32_t)cpu->r[{reg}] < (-112)": f"(int32_t)cpu->r[{reg}] < (-220)",
        f"(int32_t)cpu->r[{reg}] < 113": f"(int32_t)cpu->r[{reg}] < 221",
    }
    pattern = re.compile("|".join(re.escape(k) for k in repls))
    return pattern.sub(lambda m: repls[m.group(0)], text)


def patch_recomp_01(path: Path) -> str:
    text = path.read_text(encoding="utf-8")
    if "cpu->r[2] = ((int32_t)cpu->r[6] < 421 ? 1u : 0u);" in text:
        return "recomp_01.c: already patched"

    # Upgrade prior [-320..320] / [-160..160] patch directly if present
    if "cpu->r[2] = ((int32_t)cpu->r[6] < 321 ? 1u : 0u);" in text:
        repls = {
            "< 321 ? 1u : 0u)": "< 421 ? 1u : 0u)",
            "< (-320) ? 1u : 0u)": "< (-420) ? 1u : 0u)",
            "< 161 ? 1u : 0u)": "< 241 ? 1u : 0u)",
            "< (-160) ? 1u : 0u)": "< (-240) ? 1u : 0u)",
            "< 201 ? 1u : 0u)": "< 321 ? 1u : 0u)",
            "< (-200) ? 1u : 0u)": "< (-320) ? 1u : 0u)",
        }
        pat = re.compile("|".join(re.escape(k) for k in repls))
        text = pat.sub(lambda m: repls[m.group(0)], text)
        path.write_text(text, encoding="utf-8")
        return "recomp_01.c: upgraded to [-420..420] x [-240..240]"

    old_1 = (
        "    cpu->r[2] = ((int32_t)cpu->r[6] < 161 ? 1u : 0u);\n"
        "    { int _c = (cpu->r[2] == 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[7] < (-160) ? 1u : 0u);\n"
        "      if (_c) goto L_800188DC;\n"
        "    }\n"
        "    { int _c = (cpu->r[2] != 0u);\n"
        "      cpu->r[2] = (0u + 0u);\n"
        "      if (_c) goto L_800188E0;\n"
        "    }\n"
        "    cpu->r[2] = ((int32_t)cpu->r[8] < 113 ? 1u : 0u);\n"
        "    { int _c = (cpu->r[2] == 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[9] < (-112) ? 1u : 0u);\n"
        "      if (_c) goto L_800188DC;\n"
        "    }\n"
        "    { int _c = (cpu->r[2] != 0u);\n"
        "      cpu->r[2] = (0u + 0u);\n"
        "      if (_c) goto L_800188E0;\n"
        "    }\n"
        "    cpu->r[2] = ((int32_t)cpu->r[7] < 161 ? 1u : 0u);\n"
        "    { int _c = (cpu->r[2] == 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[6] < (-160) ? 1u : 0u);\n"
        "      if (_c) goto L_800188A8;\n"
        "    }\n"
        "    { int _c = (cpu->r[2] != 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[9] < 113 ? 1u : 0u);\n"
        "      if (_c) goto L_800188A8;\n"
        "    }\n"
        "    { int _c = (cpu->r[2] == 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[8] < (-112) ? 1u : 0u);"
    )
    new_1 = (
        old_1.replace("< 161", "< 421")
        .replace("< (-160)", "< (-420)")
        .replace("< 113", "< 241")
        .replace("< (-112)", "< (-240)")
    )
    text, _ = replace_exact(text, old_1, new_1, "recomp_01.c (block 1)")

    old_2 = (
        "    cpu->r[2] = ((int32_t)cpu->r[8] < 161 ? 1u : 0u);\n"
        "    { int _c = (cpu->r[2] == 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[9] < (-160) ? 1u : 0u);\n"
        "      if (_c) goto L_80018CDC;\n"
        "    }\n"
        "    { int _c = (cpu->r[2] != 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[10] < 113 ? 1u : 0u);\n"
        "      if (_c) goto L_80018CDC;\n"
        "    }\n"
        "    { int _c = (cpu->r[2] == 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[11] < (-112) ? 1u : 0u);\n"
        "      if (_c) goto L_80018CDC;\n"
        "    }\n"
        "    { int _c = (cpu->r[2] != 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[9] < 161 ? 1u : 0u);\n"
        "      if (_c) goto L_80018CDC;\n"
        "    }\n"
        "    { int _c = (cpu->r[2] == 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[8] < (-160) ? 1u : 0u);\n"
        "      if (_c) goto L_80018CB4;\n"
        "    }\n"
        "    { int _c = (cpu->r[2] != 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[11] < 113 ? 1u : 0u);\n"
        "      if (_c) goto L_80018CB4;\n"
        "    }\n"
        "    { int _c = (cpu->r[2] == 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[10] < (-112) ? 1u : 0u);"
    )
    new_2 = (
        old_2.replace("< 161", "< 421")
        .replace("< (-160)", "< (-420)")
        .replace("< 113", "< 241")
        .replace("< (-112)", "< (-240)")
    )
    text, _ = replace_exact(text, old_2, new_2, "recomp_01.c (block 2)")

    old_3 = (
        "void sub_800191CC(Ps1Cpu *cpu) {\n"
        "    cpu->r[5] = (uint32_t)(int32_t)(int16_t)ps1_r16(cpu, cpu->r[4] + (uint32_t)12);\n"
        "    /* nop */\n"
        "    cpu->r[2] = ((int32_t)cpu->r[5] < (-160) ? 1u : 0u);\n"
        "    { int _c = (cpu->r[2] == 0u);\n"
        "      cpu->r[3] = (0u + 0u);\n"
        "      if (_c) goto L_800191E8;\n"
        "    }\n"
        "    cpu->r[3] = (0u + (uint32_t)1);\n"
        "    goto L_800191F8;\n"
        "L_800191E8:\n"
        "    cpu->r[2] = ((int32_t)cpu->r[5] < 161 ? 1u : 0u);\n"
        "    { int _c = (cpu->r[2] != 0u);\n"
        "      /* nop */\n"
        "      if (_c) goto L_800191F8;\n"
        "    }\n"
        "    cpu->r[3] = (0u + (uint32_t)2);\n"
        "L_800191F8:\n"
        "    cpu->r[5] = (uint32_t)(int32_t)(int16_t)ps1_r16(cpu, cpu->r[4] + (uint32_t)14);\n"
        "    /* nop */\n"
        "    cpu->r[2] = ((int32_t)cpu->r[5] < (-112) ? 1u : 0u);\n"
        "    { int _c = (cpu->r[2] == 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[5] < 113 ? 1u : 0u);"
    )
    new_3 = widen_frustum_block(old_3, "5")
    text, _ = replace_exact(text, old_3, new_3, "recomp_01.c (sub_800191CC)")

    path.write_text(text, encoding="utf-8")
    return "recomp_01.c: patched"


def widen_gte_functions(text: str, reg: str = "3") -> tuple[str, bool]:
    """Find every function block containing GTE RTPT (0x4A280030u) and widen its frustum bounds."""
    marker = "ps1_gte_exec(cpu, 0x4A280030u);\n"
    idx = 0
    changed = False
    while True:
        pos = text.find(marker, idx)
        if pos < 0:
            break
        end = text.find("\n}\n", pos)
        if end < 0:
            end = len(text)
        seg = text[pos:end]
        if f"(int32_t)cpu->r[{reg}] < (-112)" in seg or f"(int32_t)cpu->r[{reg}] < (-200)" in seg:
            if f"(int32_t)cpu->r[{reg}] < (-200)" in seg:
                # Upgrade prior [-200..200] x [-160..160] to [-320..320] x [-220..220]
                up = {
                    f"(int32_t)cpu->r[{reg}] < (-200)": f"(int32_t)cpu->r[{reg}] < (-320)",
                    f"(int32_t)cpu->r[{reg}] < 201": f"(int32_t)cpu->r[{reg}] < 321",
                    f"(int32_t)cpu->r[{reg}] < (-160)": f"(int32_t)cpu->r[{reg}] < (-220)",
                    f"(int32_t)cpu->r[{reg}] < 161": f"(int32_t)cpu->r[{reg}] < 221",
                }
                pat = re.compile("|".join(re.escape(k) for k in up))
                seg = pat.sub(lambda m: up[m.group(0)], seg)
            else:
                seg = widen_frustum_block(seg, reg)
            text = text[:pos] + seg + text[end:]
            changed = True
            idx = pos + len(seg)
        else:
            idx = end
    return text, changed


def patch_recomp_02(path: Path) -> str:
    text = path.read_text(encoding="utf-8")
    text, _ = widen_gte_functions(text, "3")

    old_tick = (
        "    cpu->r[3] = ps1_r32(cpu, cpu->r[16] + (uint32_t)(-11160));\n"
        "    /* nop */\n"
        "    cpu->r[3] = (cpu->r[3] + (uint32_t)2);\n"
        "    cpu->r[3] = ((int32_t)cpu->r[3] < (int32_t)cpu->r[2] ? 1u : 0u);\n"
        "    { int _c = (cpu->r[3] == 0u);\n"
        "      cpu->r[2] = (0u + (uint32_t)1);\n"
        "      if (_c) goto L_8001F11C;\n"
        "    }\n"
        "    ps1_w32(cpu, cpu->r[17] + (uint32_t)(-11168), cpu->r[2]);\n"
        "    goto L_8001F120;\n"
        "L_8001F11C:\n"
        "    ps1_w32(cpu, cpu->r[17] + (uint32_t)(-11168), 0u);\n"
        "L_8001F120:\n"
        "    cpu->r[3] = 0x800A0000u;\n"
        "    cpu->r[2] = ps1_r32(cpu, cpu->r[3] + (uint32_t)(-11160));\n"
        "    /* nop */\n"
        "    cpu->r[2] = (cpu->r[2] + (uint32_t)2);\n"
        "    ps1_w32(cpu, cpu->r[3] + (uint32_t)(-11160), cpu->r[2]);"
    )
    new_tick = (
        "    /* 3DS Recomp: Prevent DG_HikituriFlag buffer freeze and keep DG_TickCount synchronized with ticks */\n"
        "    ps1_w32(cpu, cpu->r[17] + (uint32_t)(-11168), 0u);\n"
        "    ps1_w32(cpu, cpu->r[16] + (uint32_t)(-11160), cpu->r[2]);"
    )
    text, _ = replace_exact(text, old_tick, new_tick, "recomp_02.c (DG_TickCount)")

    path.write_text(text, encoding="utf-8")
    return "recomp_02.c: patched"


def patch_recomp_03(path: Path) -> str:
    text = path.read_text(encoding="utf-8")
    old = (
        "    { int _c = ((int32_t)cpu->r[2] >= 0);\n"
        "      cpu->r[2] = (cpu->r[16] - cpu->r[2]);\n"
        "      if (_c) goto L_80024478;\n"
        "    }\n"
        "    cpu->r[2] = (0u + (uint32_t)(-1));\n"
        "    goto L_800244C8;"
    )
    new = (
        "    if ((int32_t)cpu->r[2] >= 0) {\n"
        "      cpu->r[2] = (cpu->r[16] - cpu->r[2]);\n"
        "      goto L_80024478;\n"
        "    }\n"
        "    /* anc < 0 while SPU audio buffers: hold at base until 9f7b4 >= 0 */\n"
        "    cpu->r[2] = 0u;\n"
        "    goto L_80024478;"
    )
    text, msg = replace_exact(text, old, new, "recomp_03.c")
    path.write_text(text, encoding="utf-8")
    return msg


def patch_recomp_08(path: Path) -> str:
    text = path.read_text(encoding="utf-8")

    old_radar = (
        "    ps1_w8(cpu, cpu->r[16] + (uint32_t)472, (uint8_t)cpu->r[2]);\n"
        "    ps1_w16(cpu, cpu->r[16] + (uint32_t)468, (uint16_t)0u);\n"
        "    ps1_w16(cpu, cpu->r[16] + (uint32_t)470, (uint16_t)0u);"
    )
    new_radar = (
        "    ps1_w8(cpu, cpu->r[16] + (uint32_t)472, (uint8_t)cpu->r[2]);\n"
        "    ps1_w16(cpu, cpu->r[16] + (uint32_t)468, (uint16_t)33u);\n"
        "    ps1_w16(cpu, cpu->r[16] + (uint32_t)470, (uint16_t)0u);"
    )
    text, _ = replace_exact(text, old_radar, new_radar, "recomp_08.c (radar X)")

    old_equip = (
        "    cpu->r[2] = (cpu->r[2] + (uint32_t)(-6844));\n"
        "    cpu->r[3] = (cpu->r[3] + cpu->r[2]);\n"
        "    ps1_w32(cpu, cpu->r[4] + (uint32_t)8, cpu->r[3]);"
    )
    new_equip = (
        "    cpu->r[2] = (cpu->r[2] + (uint32_t)(-6844));\n"
        "    cpu->r[3] = (cpu->r[3] + cpu->r[2]);\n"
        "    if (cpu->r[5] == 0u) {\n"
        "        ps1_w16(cpu, cpu->r[3], (uint16_t)(int16_t)(-17));\n"
        "    } else if (cpu->r[5] == 1u) {\n"
        "        ps1_w16(cpu, cpu->r[3], (uint16_t)289u);\n"
        "    }\n"
        "    ps1_w32(cpu, cpu->r[4] + (uint32_t)8, cpu->r[3]);"
    )
    text, _ = replace_exact(text, old_equip, new_equip, "recomp_08.c (equip/weapon X)")

    path.write_text(text, encoding="utf-8")
    return "recomp_08.c: patched"


def patch_recomp_09(path: Path) -> str:
    text = path.read_text(encoding="utf-8")

    old_life1 = (
        "    cpu->r[6] = (cpu->r[5] + cpu->r[3]);\n"
        "    cpu->r[5] = (0u + (uint32_t)16);\n"
        "    cpu->r[6] = (cpu->r[6] + (uint32_t)(-16));"
    )
    new_life1 = (
        "    cpu->r[6] = (cpu->r[5] + cpu->r[3]);\n"
        "    cpu->r[5] = (uint32_t)(-16);\n"
        "    cpu->r[6] = (cpu->r[6] + (uint32_t)(-16));"
    )
    text, _ = replace_exact(text, old_life1, new_life1, "recomp_09.c (life default X)")

    old_life2 = (
        "    ps1_w16(cpu, cpu->r[3] + (uint32_t)10, (uint16_t)cpu->r[2]);\n"
        "    cpu->r[2] = (0u + (uint32_t)16);\n"
        "    ps1_w16(cpu, cpu->r[3] + (uint32_t)2, (uint16_t)cpu->r[2]);"
    )
    new_life2 = (
        "    ps1_w16(cpu, cpu->r[3] + (uint32_t)10, (uint16_t)cpu->r[2]);\n"
        "    cpu->r[2] = (uint32_t)(-16);\n"
        "    ps1_w16(cpu, cpu->r[3] + (uint32_t)2, (uint16_t)cpu->r[2]);"
    )
    text, _ = replace_exact(text, old_life2, new_life2, "recomp_09.c (life bar_x)")

    old_boss_life = (
        "    cpu->r[2] = (cpu->r[2] | 0x8000u);\n"
        "    cpu->r[6] = (cpu->r[6] + cpu->r[3]);\n"
        "    cpu->r[6] = (cpu->r[6] + (uint32_t)(-16));"
    )
    new_boss_life = (
        "    cpu->r[2] = (cpu->r[2] | 0x8000u);\n"
        "    cpu->r[6] = (cpu->r[6] + cpu->r[3]);\n"
        "    cpu->r[6] = (cpu->r[6] + (uint32_t)(-16));\n"
        "    cpu->r[5] = (uint32_t)((int32_t)cpu->r[5] - 32);"
    )
    text, _ = replace_exact(text, old_boss_life, new_boss_life, "recomp_09.c (boss life X)")

    path.write_text(text, encoding="utf-8")
    return "recomp_09.c: patched"


def patch_recomp_16(path: Path) -> str:
    text = path.read_text(encoding="utf-8")
    if "((int32_t)cpu->r[2] < (-320) ? 1u : 0u);" in text:
        return "recomp_16.c: already patched"
    if "((int32_t)cpu->r[2] < (-200) ? 1u : 0u);" in text:
        up = {
            "< (-200) ? 1u : 0u)": "< (-320) ? 1u : 0u)",
            "< 201 ? 1u : 0u)": "< 321 ? 1u : 0u)",
            "< (-160) ? 1u : 0u)": "< (-220) ? 1u : 0u)",
            "< 161 ? 1u : 0u)": "< 221 ? 1u : 0u)",
        }
        pat = re.compile("|".join(re.escape(k) for k in up))
        text = pat.sub(lambda m: up[m.group(0)], text)
        path.write_text(text, encoding="utf-8")
        return "recomp_16.c: upgraded to [-320..320] x [-220..220]"

    old_1 = (
        "    cpu->r[2] = ((int32_t)cpu->r[2] < (-160) ? 1u : 0u);\n"
        "    { int _c = (cpu->r[2] != 0u);\n"
        "      cpu->r[2] = (cpu->r[17] - cpu->r[16]);\n"
        "      if (_c) goto L_80070448;\n"
        "    }\n"
        "    cpu->r[2] = ((int32_t)cpu->r[2] < 161 ? 1u : 0u);\n"
        "    { int _c = (cpu->r[2] == 0u);\n"
        "      cpu->r[2] = (cpu->r[18] + cpu->r[16]);\n"
        "      if (_c) goto L_80070448;\n"
        "    }\n"
        "    cpu->r[2] = ((int32_t)cpu->r[2] < (-112) ? 1u : 0u);\n"
        "    { int _c = (cpu->r[2] != 0u);\n"
        "      cpu->r[2] = (cpu->r[18] - cpu->r[16]);\n"
        "      if (_c) goto L_80070448;\n"
        "    }\n"
        "    cpu->r[2] = ((int32_t)cpu->r[2] < 113 ? 1u : 0u);"
    )
    new_1 = widen_frustum_block(old_1, "2")
    text, _ = replace_exact(text, old_1, new_1, "recomp_16.c (block 1)")

    old_2 = (
        "    cpu->r[2] = ((int32_t)cpu->r[3] < (-112) ? 1u : 0u);\n"
        "    { int _c = (cpu->r[2] != 0u);\n"
        "      cpu->r[2] = ((int32_t)cpu->r[3] < 113 ? 1u : 0u);\n"
        "      if (_c) goto L_80070C58;\n"
        "    }"
    )
    new_2 = widen_frustum_block(old_2, "3")
    text, _ = replace_exact(text, old_2, new_2, "recomp_16.c (block 2)")

    path.write_text(text, encoding="utf-8")
    return "recomp_16.c: patched"


def patch_fog_overlay(path: Path, optional: bool = False) -> str:
    text = path.read_text(encoding="utf-8")
    if "ps1_gte_exec(cpu, 0x4A280030u);\n" not in text:
        if optional:
            return f"overlays/{path.name}: skipped (deduped to shared)"
        raise RuntimeError(f"{path.name}: FogBoundChanl marker not found")
    text, changed = widen_gte_functions(text, "3")

    old_bound_clip = (
        "    cpu->r[2] = 0x800B0000u;\n"
        "    cpu->r[25] = (cpu->r[2] + (uint32_t)(-18064));\n"
        "    cpu->r[15] = ps1_lwl(cpu, cpu->r[25] + (uint32_t)3, cpu->r[15]);\n"
        "    cpu->r[15] = ps1_lwr(cpu, cpu->r[25] + (uint32_t)0, cpu->r[15]);\n"
        "    cpu->r[1] = 0x1F800000u;\n"
        "    ps1_swl(cpu, cpu->r[1] + (uint32_t)147, cpu->r[15]);\n"
        "    cpu->r[1] = 0x1F800000u;\n"
        "    ps1_swr(cpu, cpu->r[1] + (uint32_t)144, cpu->r[15]);\n"
        "    cpu->r[2] = 0x800B0000u;\n"
        "    cpu->r[25] = (cpu->r[2] + (uint32_t)(-18068));\n"
        "    cpu->r[15] = ps1_lwl(cpu, cpu->r[25] + (uint32_t)3, cpu->r[15]);\n"
        "    cpu->r[15] = ps1_lwr(cpu, cpu->r[25] + (uint32_t)0, cpu->r[15]);\n"
        "    cpu->r[1] = 0x1F800000u;\n"
        "    ps1_swl(cpu, cpu->r[1] + (uint32_t)151, cpu->r[15]);\n"
        "    cpu->r[1] = 0x1F800000u;\n"
        "    ps1_swr(cpu, cpu->r[1] + (uint32_t)148, cpu->r[15]);"
    )
    new_bound_clip = (
        "    /* 3DS Widescreen: widen fog DG_Bound scratchpad clip rect from [-160..160]x[-112..112] to [-420..420]x[-240..240] */\n"
        "    cpu->r[1] = 0x1F800000u;\n"
        "    ps1_w16(cpu, cpu->r[1] + (uint32_t)144, (uint16_t)(int16_t)420);\n"
        "    ps1_w16(cpu, cpu->r[1] + (uint32_t)146, (uint16_t)(int16_t)240);\n"
        "    ps1_w16(cpu, cpu->r[1] + (uint32_t)148, (uint16_t)(int16_t)(-420));\n"
        "    ps1_w16(cpu, cpu->r[1] + (uint32_t)150, (uint16_t)(int16_t)(-240));"
    )
    if old_bound_clip in text:
        text = text.replace(old_bound_clip, new_bound_clip, 1)
        changed = True

    if changed:
        path.write_text(text, encoding="utf-8")
        return f"overlays/{path.name}: patched"
    if "(int32_t)cpu->r[3] < (-320)" in text:
        return f"overlays/{path.name}: already patched"
    if optional:
        return f"overlays/{path.name}: no fog frustum"
    raise RuntimeError(f"{path.name}: expected frustum bounds not found")


def patch_ovl_opening(path: Path) -> str:
    text = path.read_text(encoding="utf-8")
    old = (
        "    ps1_call_indirect(cpu, 0x80037CD8u);\n"
        "    cpu->r[3] = (0u + (uint32_t)(-1));\n"
        "    { int _c = (cpu->r[2] != cpu->r[3]);"
    )
    new = (
        "    ps1_call_indirect(cpu, 0x80037CD8u);\n"
        "    cpu->r[3] = (0u + (uint32_t)(-1));\n"
        "    {\n"
        "        static int s_act2_wait = 0;\n"
        "        if (++s_act2_wait > 30) {\n"
        "            cpu->r[2] = cpu->r[3]; /* Force match to -1 on timeout */\n"
        "            s_act2_wait = 0;\n"
        "        }\n"
        "    }\n"
        "    { int _c = (cpu->r[2] != cpu->r[3]);"
    )
    text, msg = replace_exact(text, old, new, "overlays/ovl_opening.c")
    path.write_text(text, encoding="utf-8")
    return msg


def patch_ovl_title(path: Path) -> str:
    text = path.read_text(encoding="utf-8")
    old = (
        "    cpu->r[16] = (uint32_t)ps1_r16(cpu, cpu->r[2] + (uint32_t)0);\n"
        "    cpu->r[2] = 0x800E0000u;\n"
        "    cpu->r[2] = ps1_r32(cpu, cpu->r[2] + (uint32_t)(-27952));"
    )
    new = (
        "    cpu->r[16] = (uint32_t)ps1_r16(cpu, cpu->r[2] + (uint32_t)0);\n"
        "\n"
        "    /* Ensure DG_UnDrawFrameCount is cleared so title displays and input is active */\n"
        "    if (ps1_r32(cpu, 0x800AB380u) > 10u) {\n"
        "        ps1_w32(cpu, 0x800AB380u, 0u);\n"
        "    }\n"
        "\n"
        "    cpu->r[2] = 0x800E0000u;\n"
        "    cpu->r[2] = ps1_r32(cpu, cpu->r[2] + (uint32_t)(-27952));"
    )
    text, msg = replace_exact(text, old, new, "overlays/ovl_title.c")
    path.write_text(text, encoding="utf-8")
    return msg


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Apply 3DS Hor+ widescreen, corner HUD, and runtime patches to lifted C files."
    )
    parser.add_argument(
        "--recomp-dir",
        type=Path,
        default=Path("src/recomp"),
        help="Path to lifted recomp output directory (default: src/recomp)",
    )
    args = parser.parse_args()
    rdir: Path = args.recomp_dir
    ovl_dir = rdir / "overlays"

    logs = [
        patch_recomp_01(rdir / "recomp_01.c"),
        patch_recomp_02(rdir / "recomp_02.c"),
        patch_recomp_03(rdir / "recomp_03.c"),
        patch_recomp_08(rdir / "recomp_08.c"),
        patch_recomp_09(rdir / "recomp_09.c"),
        patch_recomp_16(rdir / "recomp_16.c"),
        patch_ovl_opening(ovl_dir / "ovl_opening.c"),
        patch_ovl_title(ovl_dir / "ovl_title.c"),
    ]
    for name in FOG_OVERLAYS:
        logs.append(patch_fog_overlay(ovl_dir / name, optional=True))
    for sh_path in sorted(ovl_dir.glob("ovl_shared_*.c")):
        msg = patch_fog_overlay(sh_path, optional=True)
        if "patched" in msg:
            logs.append(msg)

    # Also widen DG_Bound horizontal/vertical culling in Disc 3 (SLPM_862.49) if present
    d3_r01 = rdir.parent / "recomp_disc3" / "recomp_01.c"
    if d3_r01.exists():
        txt = d3_r01.read_text(encoding="utf-8")
        if "< 421 ? 1u : 0u)" not in txt:
            repls = {
                "< 321 ? 1u : 0u)": "< 421 ? 1u : 0u)",
                "< (-320) ? 1u : 0u)": "< (-420) ? 1u : 0u)",
                "< 161 ? 1u : 0u)": "< 241 ? 1u : 0u)",
                "< (-160) ? 1u : 0u)": "< (-240) ? 1u : 0u)",
                "< 113 ? 1u : 0u)": "< 241 ? 1u : 0u)",
                "< (-112) ? 1u : 0u)": "< (-240) ? 1u : 0u)",
            }
            if "< 321 ? 1u : 0u)" not in txt:
                repls["< 161 ? 1u : 0u)"] = "< 421 ? 1u : 0u)"
                repls["< (-160) ? 1u : 0u)"] = "< (-420) ? 1u : 0u)"
            pat = re.compile("|".join(re.escape(k) for k in repls))
            new_txt = pat.sub(lambda m: repls[m.group(0)], txt)
            if new_txt != txt:
                d3_r01.write_text(new_txt, encoding="utf-8")
                logs.append("recomp_disc3/recomp_01.c: widened culling to [-420..420] x [-240..240]")
        else:
            logs.append("recomp_disc3/recomp_01.c: already patched")

    d3_r02 = rdir.parent / "recomp_disc3" / "recomp_02.c"
    if d3_r02.exists():
        txt = d3_r02.read_text(encoding="utf-8")
        new_txt, changed = widen_gte_functions(txt, "3")
        if changed:
            d3_r02.write_text(new_txt, encoding="utf-8")
            logs.append("recomp_disc3/recomp_02.c: widened GTE culling to [-320..320] x [-220..220]")

    for line in logs:
        print(" ", line)
    print(f"Applied all 3DS patches under {rdir}.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
