#!/usr/bin/env python3
"""MIPS R3000A -> C static lifter for Metal Gear Solid (SLPM_862.47)."""

import argparse
import struct
from pathlib import Path

TEXT_START = 0x800148B8
TEXT_END = 0x8009D2DC
FUNCS_PER_CHUNK = 100

REG_NAMES = [
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
    "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
    "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
    "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra",
]

LOAD_OPCODES = {32, 33, 34, 35, 36, 37, 38}  # lb, lh, lwl, lw, lbu, lhu, lwr


def s16(imm: int) -> int:
    return imm - 0x10000 if (imm & 0x8000) else imm


def fmt_simm(imm: int) -> str:
    v = s16(imm)
    return f"({v})" if v < 0 else str(v)


def r_expr(reg: int) -> str:
    return "0u" if reg == 0 else f"cpu->r[{reg}]"


def sr_expr(reg: int) -> str:
    return "0" if reg == 0 else f"(int32_t)cpu->r[{reg}]"


def w_stmt(reg: int, expr: str) -> str:
    if reg == 0:
        return f"(void)({expr});"
    return f"cpu->r[{reg}] = {expr};"


def decode_fields(w: int) -> tuple[int, int, int, int, int, int, int, int]:
    op = (w >> 26) & 0x3F
    rs = (w >> 21) & 0x1F
    rt = (w >> 16) & 0x1F
    rd = (w >> 11) & 0x1F
    sa = (w >> 6) & 0x1F
    fn = w & 0x3F
    imm = w & 0xFFFF
    target = w & 0x03FFFFFF
    return op, rs, rt, rd, sa, fn, imm, target


def is_branch_or_jump(w: int) -> bool:
    op = (w >> 26) & 0x3F
    if op in (1, 2, 3, 4, 5, 6, 7):
        return True
    if op == 0 and (w & 0x3F) in (8, 9):  # jr, jalr
        return True
    return False


def get_load_dest(w: int) -> int:
    """Return destination GPR if instruction has a 1-cycle load delay slot, else 0."""
    op, rs, rt, rd, sa, fn, imm, _ = decode_fields(w)
    if op in LOAD_OPCODES:
        return rt
    if op in (0x10, 0x12) and rs in (0, 2):  # mfc0, mfc2, cfc2
        return rt
    return 0


def reads_gpr(w: int, reg: int) -> bool:
    """Conservative check whether instruction w reads GPR `reg`."""
    if reg == 0:
        return False
    op, rs, rt, rd, sa, fn, imm, _ = decode_fields(w)
    if op == 0:
        if fn in (0, 2, 3):  # sll, srl, sra
            return rt == reg
        if fn in (4, 6, 7, 24, 25, 26, 27, 32, 33, 34, 35, 36, 37, 38, 39, 42, 43):
            return rs == reg or rt == reg
        if fn in (8, 9):  # jr, jalr
            return rs == reg
        return False
    if op in (1, 6, 7, 8, 9, 10, 11, 12, 13, 14):
        return rs == reg
    if op in (4, 5):  # beq, bne
        return rs == reg or rt == reg
    if op in LOAD_OPCODES or op in (50, 58):  # loads, lwc2, swc2
        return rs == reg
    if op in (40, 41, 42, 43, 46):  # sb, sh, swl, sw, swr
        return rs == reg or rt == reg
    if op in (0x10, 0x12) and rs in (4, 6):  # mtc0, mtc2, ctc2
        return rt == reg
    return False


class MipsLifter:
    def __init__(self, exe_bytes: bytes, prefix: str = ""):
        self.prefix = prefix
        self.exe = exe_bytes
        magic = exe_bytes[:8]
        if magic != b"PS-X EXE":
            raise ValueError(f"Invalid PS-X EXE magic: {magic!r}")
        (
            self.entry_pc,
            self.init_gp,
            self.t_addr,
            self.t_size,
            self.d_addr,
            self.d_size,
            self.b_addr,
            self.b_size,
            self.sp_base,
            self.sp_off,
        ) = struct.unpack_from("<10I", exe_bytes, 0x10)
        self.image = exe_bytes[0x800:]
        self.img_end = self.t_addr + len(self.image)
        self.warnings: list[str] = []
        self.unsupported: list[tuple[int, int]] = []
        self.total_insns = 0

    def rd32(self, addr: int) -> int:
        return struct.unpack_from("<I", self.image, addr - self.t_addr)[0]

    def discover_functions(self) -> tuple[list[tuple[int, int]], set[int]]:
        """Discover (start, end) function ranges and 0x80xxxxxx data pointers."""
        data_ptrs: set[int] = set()
        for addr in list(range(self.t_addr, TEXT_START, 4)) + list(range(TEXT_END, self.img_end, 4)):
            v = self.rd32(addr)
            if TEXT_START <= v < TEXT_END and (v & 3) == 0:
                data_ptrs.add(v)

        funcs: set[int] = {TEXT_START, self.entry_pc, 0x80090C94}
        branch_targets: set[int] = set()

        for addr in range(TEXT_START, TEXT_END, 4):
            w = self.rd32(addr)
            op = (w >> 26) & 0x3F
            if op == 3:  # jal
                t = ((addr + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
                if TEXT_START <= t < TEXT_END:
                    funcs.add(t)
            elif op == 2:  # j
                t = ((addr + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
                branch_targets.add(t)
            elif op in (1, 4, 5, 6, 7):
                t = addr + 4 + (s16(w & 0xFFFF) << 2)
                branch_targets.add(t)

        # BIOS stubs: addiu $t2, $zero, 0xA0/B0/C0; jr $t2
        for addr in range(TEXT_START, TEXT_END - 8, 4):
            w0, w1 = self.rd32(addr), self.rd32(addr + 4)
            if w0 in (0x240A00A0, 0x240A00B0, 0x240A00C0) and w1 == 0x01400008:
                funcs.add(addr)

        # Function prologues: addiu $sp, $sp, -N (0x27BD8000..0x27BDFFFF)
        for addr in range(TEXT_START, TEXT_END, 4):
            w = self.rd32(addr)
            if (w & 0xFFFF8000) == 0x27BD8000 and addr not in branch_targets:
                if addr == TEXT_START or not is_branch_or_jump(self.rd32(addr - 4)):
                    funcs.add(addr)

        # Scan for jr $ra + delay + optional nops -> next function start
        # Only split if no branch/j in the current block jumps >= nxt
        max_branch_from_prev = TEXT_START
        has_indirect_jr = False
        cur_func_start = TEXT_START
        for addr in range(TEXT_START, TEXT_END - 8, 4):
            if addr in funcs:
                cur_func_start = addr
                max_branch_from_prev = addr
                has_indirect_jr = False
            w = self.rd32(addr)
            op = (w >> 26) & 0x3F
            if op in (1, 4, 5, 6, 7):
                t = addr + 4 + (s16(w & 0xFFFF) << 2)
                if t > max_branch_from_prev:
                    max_branch_from_prev = t
            elif op == 2:
                t = ((addr + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
                if TEXT_START <= t < TEXT_END and t > max_branch_from_prev:
                    # Could be a tail call or forward branch; only treat small forward jumps as intra-func
                    if t - addr < 0x1000:
                        max_branch_from_prev = t
            elif op == 0 and (w & 0x3F) == 8:
                rs = (w >> 21) & 0x1F
                if rs != 31:
                    has_indirect_jr = True

            if w == 0x03E00008:  # jr $ra
                nxt = addr + 8
                while nxt < TEXT_END and self.rd32(nxt) == 0:
                    nxt += 4
                if nxt < TEXT_END and nxt not in funcs and nxt not in branch_targets:
                    if nxt > max_branch_from_prev and not has_indirect_jr:
                        funcs.add(nxt)
                    elif nxt > max_branch_from_prev and (nxt in data_ptrs or (self.rd32(nxt) & 0xFFFF0000) == 0x27BD0000):
                        # Even with an indirect jr earlier, a clear prologue or data_ptr not inside switch
                        funcs.add(nxt)

        sorted_starts = sorted(funcs)
        ranges: list[tuple[int, int]] = []
        for i, s in enumerate(sorted_starts):
            e = sorted_starts[i + 1] if i + 1 < len(sorted_starts) else TEXT_END
            ranges.append((s, e))
        return ranges, data_ptrs

    def emit_simple_insn(self, addr: int, w: int, dst_override: str | None = None) -> str:
        """Emit C for a non-branch/non-jump instruction. If dst_override is set, write load result there."""
        op, rs, rt, rd, sa, fn, imm, _ = decode_fields(w)
        simm = s16(imm)

        def assign(reg: int, expr: str) -> str:
            if dst_override is not None and reg != 0:
                return f"{dst_override} = {expr};"
            return w_stmt(reg, expr)

        if op == 0:
            if w == 0:
                return "/* nop */"
            if fn == 0:  # sll
                return assign(rd, f"({r_expr(rt)} << {sa})")
            if fn == 2:  # srl
                return assign(rd, f"({r_expr(rt)} >> {sa})")
            if fn == 3:  # sra
                return assign(rd, f"(uint32_t)({sr_expr(rt)} >> {sa})")
            if fn == 4:  # sllv
                return assign(rd, f"({r_expr(rt)} << ({r_expr(rs)} & 31u))")
            if fn == 6:  # srlv
                return assign(rd, f"({r_expr(rt)} >> ({r_expr(rs)} & 31u))")
            if fn == 7:  # srav
                return assign(rd, f"(uint32_t)({sr_expr(rt)} >> ({r_expr(rs)} & 31u))")
            if fn == 12:  # syscall
                code = (w >> 6) & 0xFFFFF
                return f"cpu->pc = 0x{addr:08X}u; ps1_syscall(cpu, 0x{code:X}u);"
            if fn == 13:  # break
                code = (w >> 6) & 0xFFFFF
                return f"cpu->pc = 0x{addr:08X}u; ps1_syscall(cpu, 0x80000000u | 0x{code:X}u); /* break */"
            if fn == 16:  # mfhi
                return assign(rd, "cpu->hi")
            if fn == 17:  # mthi
                return f"cpu->hi = {r_expr(rs)};"
            if fn == 18:  # mflo
                return assign(rd, "cpu->lo")
            if fn == 19:  # mtlo
                return f"cpu->lo = {r_expr(rs)};"
            if fn == 24:  # mult
                return (
                    f"{{ int64_t _m = (int64_t){sr_expr(rs)} * (int64_t){sr_expr(rt)}; "
                    f"cpu->lo = (uint32_t)_m; cpu->hi = (uint32_t)((uint64_t)_m >> 32); }}"
                )
            if fn == 25:  # multu
                return (
                    f"{{ uint64_t _m = (uint64_t){r_expr(rs)} * (uint64_t){r_expr(rt)}; "
                    f"cpu->lo = (uint32_t)_m; cpu->hi = (uint32_t)(_m >> 32); }}"
                )
            if fn == 26:  # div
                return (
                    f"{{ int32_t _d = {sr_expr(rt)}, _n = {sr_expr(rs)}; "
                    f"if (_d == 0) {{ cpu->lo = (_n >= 0) ? 0xFFFFFFFFu : 1u; cpu->hi = (uint32_t)_n; }} "
                    f"else if (_n == (int32_t)0x80000000u && _d == -1) {{ cpu->lo = 0x80000000u; cpu->hi = 0u; }} "
                    f"else {{ cpu->lo = (uint32_t)(_n / _d); cpu->hi = (uint32_t)(_n % _d); }} }}"
                )
            if fn == 27:  # divu
                return (
                    f"{{ uint32_t _d = {r_expr(rt)}, _n = {r_expr(rs)}; "
                    f"if (_d == 0) {{ cpu->lo = 0xFFFFFFFFu; cpu->hi = _n; }} "
                    f"else {{ cpu->lo = _n / _d; cpu->hi = _n % _d; }} }}"
                )
            if fn in (32, 33):  # add, addu
                return assign(rd, f"({r_expr(rs)} + {r_expr(rt)})")
            if fn in (34, 35):  # sub, subu
                return assign(rd, f"({r_expr(rs)} - {r_expr(rt)})")
            if fn == 36:  # and
                return assign(rd, f"({r_expr(rs)} & {r_expr(rt)})")
            if fn == 37:  # or
                return assign(rd, f"({r_expr(rs)} | {r_expr(rt)})")
            if fn == 38:  # xor
                return assign(rd, f"({r_expr(rs)} ^ {r_expr(rt)})")
            if fn == 39:  # nor
                return assign(rd, f"(~({r_expr(rs)} | {r_expr(rt)}))")
            if fn == 42:  # slt
                return assign(rd, f"({sr_expr(rs)} < {sr_expr(rt)} ? 1u : 0u)")
            if fn == 43:  # sltu
                return assign(rd, f"({r_expr(rs)} < {r_expr(rt)} ? 1u : 0u)")

        elif op in (8, 9):  # addi, addiu
            return assign(rt, f"({r_expr(rs)} + (uint32_t){fmt_simm(imm)})")
        elif op == 10:  # slti
            return assign(rt, f"({sr_expr(rs)} < {fmt_simm(imm)} ? 1u : 0u)")
        elif op == 11:  # sltiu
            return assign(rt, f"({r_expr(rs)} < (uint32_t){fmt_simm(imm)} ? 1u : 0u)")
        elif op == 12:  # andi
            return assign(rt, f"({r_expr(rs)} & 0x{imm:04X}u)")
        elif op == 13:  # ori
            return assign(rt, f"({r_expr(rs)} | 0x{imm:04X}u)")
        elif op == 14:  # xori
            return assign(rt, f"({r_expr(rs)} ^ 0x{imm:04X}u)")
        elif op == 15:  # lui
            return assign(rt, f"0x{imm << 16:08X}u")

        elif op == 0x10:  # COP0
            if rs == 0:  # mfc0
                return assign(rt, f"cpu->cop0[{rd}]")
            if rs == 4:  # mtc0
                return f"cpu->cop0[{rd}] = {r_expr(rt)};"
            if rs >= 16 and fn == 0x10:  # rfe
                return "cpu->cop0[12] = (cpu->cop0[12] & ~0xFu) | ((cpu->cop0[12] >> 2) & 0xFu); /* rfe */"

        elif op == 0x12:  # COP2 / GTE
            if rs == 0:  # mfc2
                return assign(rt, f"ps1_gte_mfc2(cpu, {rd})")
            if rs == 2:  # cfc2
                return assign(rt, f"ps1_gte_cfc2(cpu, {rd})")
            if rs == 4:  # mtc2
                return f"ps1_gte_mtc2(cpu, {rd}, {r_expr(rt)});"
            if rs == 6:  # ctc2
                return f"ps1_gte_ctc2(cpu, {rd}, {r_expr(rt)});"
            if rs >= 16:  # GTE command
                return f"ps1_gte_exec(cpu, 0x{w:08X}u);"

        elif op == 32:  # lb
            return assign(rt, f"(uint32_t)(int32_t)(int8_t)ps1_r8(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)})")
        elif op == 33:  # lh
            return assign(rt, f"(uint32_t)(int32_t)(int16_t)ps1_r16(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)})")
        elif op == 34:  # lwl
            return assign(rt, f"ps1_lwl(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)}, {r_expr(rt)})")
        elif op == 35:  # lw
            return assign(rt, f"ps1_r32(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)})")
        elif op == 36:  # lbu
            return assign(rt, f"(uint32_t)ps1_r8(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)})")
        elif op == 37:  # lhu
            return assign(rt, f"(uint32_t)ps1_r16(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)})")
        elif op == 38:  # lwr
            return assign(rt, f"ps1_lwr(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)}, {r_expr(rt)})")
        elif op == 40:  # sb
            return f"ps1_w8(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)}, (uint8_t){r_expr(rt)});"
        elif op == 41:  # sh
            return f"ps1_w16(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)}, (uint16_t){r_expr(rt)});"
        elif op == 42:  # swl
            return f"ps1_swl(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)}, {r_expr(rt)});"
        elif op == 43:  # sw
            return f"ps1_w32(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)}, {r_expr(rt)});"
        elif op == 46:  # swr
            return f"ps1_swr(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)}, {r_expr(rt)});"
        elif op == 50:  # lwc2
            return f"ps1_gte_mtc2(cpu, {rt}, ps1_r32(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)}));"
        elif op == 58:  # swc2
            return f"ps1_w32(cpu, {r_expr(rs)} + (uint32_t){fmt_simm(imm)}, ps1_gte_mfc2(cpu, {rt}));"

        self.unsupported.append((addr, w))
        return f"/* UNSUPPORTED 0x{addr:08X}: 0x{w:08X} */"

    def lift_function(
        self,
        fstart: int,
        fend: int,
        func_set: set[int],
        data_ptrs: set[int],
    ) -> str:
        # Collect internal labels needed (branch targets, j targets inside func, switch targets)
        labels: set[int] = set()
        switch_targets = sorted(p for p in data_ptrs if fstart <= p < fend)
        labels.update(switch_targets)

        for addr in range(fstart, fend, 4):
            w = self.rd32(addr)
            op = (w >> 26) & 0x3F
            if op in (1, 4, 5, 6, 7):
                t = addr + 4 + (s16(w & 0xFFFF) << 2)
                if fstart <= t < fend:
                    labels.add(t)
            elif op == 2:
                t = ((addr + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
                if fstart <= t < fend:
                    labels.add(t)

        lines: list[str] = [f"void {self.prefix}sub_{fstart:08X}(Ps1Cpu *cpu) {{"]
        addr = fstart
        while addr < fend:
            if addr in labels:
                lines.append(f"L_{addr:08X}:")
            w = self.rd32(addr)
            op, rs, rt, rd, sa, fn, imm, target = decode_fields(w)
            self.total_insns += 1

            # Check branch / jump instructions (with delay slot)
            if is_branch_or_jump(w):
                delay_addr = addr + 4
                dw = self.rd32(delay_addr) if delay_addr < self.img_end else 0
                if delay_addr < fend:
                    self.total_insns += 1
                delay_c = self.emit_simple_insn(delay_addr, dw) if not is_branch_or_jump(dw) else "/* nested branch in delay slot */"

                if op == 2:  # j
                    t = ((addr + 4) & 0xF0000000) | (target << 2)
                    if fstart <= t < fend:
                        lines.append(f"    {delay_c}")
                        lines.append(f"    goto L_{t:08X};")
                    elif t in func_set:
                        lines.append(f"    {delay_c}")
                        lines.append(f"    {self.prefix}sub_{t:08X}(cpu); return;")
                    else:
                        lines.append(f"    {delay_c}")
                        lines.append(f"    ps1_call_indirect(cpu, 0x{t:08X}u); return;")
                elif op == 3:  # jal
                    t = ((addr + 4) & 0xF0000000) | (target << 2)
                    lines.append(f"    cpu->r[31] = 0x{addr + 8:08X}u;")
                    lines.append(f"    {delay_c}")
                    if t in func_set:
                        lines.append(f"    {self.prefix}sub_{t:08X}(cpu);")
                    else:
                        lines.append(f"    ps1_call_indirect(cpu, 0x{t:08X}u);")
                elif op == 0 and fn == 8:  # jr
                    if rs == 31:
                        lines.append(f"    {delay_c}")
                        lines.append("    return;")
                    else:
                        lines.append(f"    {{ uint32_t _t = {r_expr(rs)}; {delay_c}")
                        lines.append("      if (_t == 0xA0u) { ps1_bios_a0(cpu); return; }")
                        lines.append("      if (_t == 0xB0u) { ps1_bios_b0(cpu); return; }")
                        lines.append("      if (_t == 0xC0u) { ps1_bios_c0(cpu); return; }")
                        if switch_targets:
                            lines.append("      switch (_t) {")
                            for st in switch_targets:
                                lines.append(f"        case 0x{st:08X}u: goto L_{st:08X};")
                            lines.append("        default: ps1_call_indirect(cpu, _t); return;")
                            lines.append("      }")
                        else:
                            lines.append("      ps1_call_indirect(cpu, _t); return;")
                        lines.append("    }")
                elif op == 0 and fn == 9:  # jalr
                    lines.append(f"    {{ uint32_t _t = {r_expr(rs)};")
                    if rd != 0:
                        lines.append(f"      cpu->r[{rd}] = 0x{addr + 8:08X}u;")
                    lines.append(f"      {delay_c}")
                    lines.append("      ps1_call_indirect(cpu, _t);")
                    lines.append("    }")
                else:
                    # Conditional branch
                    t = addr + 4 + (s16(imm) << 2)
                    link = False
                    if op == 4:
                        cond = f"{r_expr(rs)} == {r_expr(rt)}"
                    elif op == 5:
                        cond = f"{r_expr(rs)} != {r_expr(rt)}"
                    elif op == 6:
                        cond = f"{sr_expr(rs)} <= 0"
                    elif op == 7:
                        cond = f"{sr_expr(rs)} > 0"
                    elif op == 1:
                        if rt == 0:
                            cond = f"{sr_expr(rs)} < 0"
                        elif rt == 1:
                            cond = f"{sr_expr(rs)} >= 0"
                        elif rt == 16:
                            cond = f"{sr_expr(rs)} < 0"
                            link = True
                        elif rt == 17:
                            cond = f"{sr_expr(rs)} >= 0"
                            link = True
                        else:
                            cond = "0"
                            self.unsupported.append((addr, w))
                    else:
                        cond = "0"

                    lines.append(f"    {{ int _c = ({cond});")
                    if link:
                        lines.append(f"      cpu->r[31] = 0x{addr + 8:08X}u;")
                    lines.append(f"      {delay_c}")
                    if fstart <= t < fend:
                        lines.append(f"      if (_c) goto L_{t:08X};")
                    elif t in func_set:
                        lines.append(f"      if (_c) {{ {self.prefix}sub_{t:08X}(cpu); return; }}")
                    else:
                        lines.append(f"      if (_c) {{ ps1_call_indirect(cpu, 0x{t:08X}u); return; }}")
                    lines.append("    }")

                if delay_addr in labels and delay_addr < fend:
                    lines.append(f"    goto L_{delay_addr:08X}_skip;")
                    lines.append(f"L_{delay_addr:08X}:")
                    lines.append(f"    {delay_c}")
                    if delay_addr + 4 < fend:
                        lines.append(f"    goto L_{delay_addr + 4:08X};")
                        labels.add(delay_addr + 4)
                    elif fend in func_set:
                        lines.append(f"    {self.prefix}sub_{fend:08X}(cpu); return;")
                    else:
                        lines.append(f"    ps1_call_indirect(cpu, 0x{fend:08X}u); return;")
                    lines.append(f"L_{delay_addr:08X}_skip: ;")

                addr += 8
                continue

            # Check load delay slot hazard:
            # If this is a load into `ld_reg != 0` and next insn is not a label/branch and reads `ld_reg`
            # (excluding lwl/lwr pair into same register), defer commit until after next insn.
            ld_reg = get_load_dest(w)
            nxt_addr = addr + 4
            if ld_reg != 0 and nxt_addr < fend and nxt_addr not in labels:
                nw = self.rd32(nxt_addr)
                nop = (nw >> 26) & 0x3F
                is_lwl_lwr_pair = (op in (34, 38) and nop in (34, 38) and ((nw >> 16) & 0x1F) == ld_reg)
                if not is_branch_or_jump(nw) and not is_lwl_lwr_pair and reads_gpr(nw, ld_reg):
                    self.total_insns += 1
                    load_c = self.emit_simple_insn(addr, w, dst_override="_ld")
                    next_c = self.emit_simple_insn(nxt_addr, nw)
                    lines.append(f"    {{ uint32_t _ld; {load_c} {next_c} cpu->r[{ld_reg}] = _ld; }}")
                    addr += 8
                    continue

            lines.append(f"    {self.emit_simple_insn(addr, w)}")
            addr += 4

        if fend in func_set:
            lines.append(f"    {self.prefix}sub_{fend:08X}(cpu);")
        lines.append("}")
        return "\n".join(lines)


def write_outputs(lifter: MipsLifter, ranges: list[tuple[int, int]], data_ptrs: set[int], out_dir: Path) -> list[Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    func_set = {s for s, _ in ranges}
    generated_files: list[Path] = []

    pfx = lifter.prefix
    guard = f"{pfx.upper()}RECOMP_FUNCS_H"
    hdr_name = f"{pfx}recomp_funcs.h"

    # 1. recomp_funcs.h
    header_lines = [
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        "#include <stdint.h>",
        '#include "ps1_cpu.h"',
        '#include "ps1_mem.h"',
        "",
        f"#define {pfx.upper()}PS1_EXE_ENTRY_PC 0x{lifter.entry_pc:08X}u",
        f"#define {pfx.upper()}PS1_EXE_LOAD_ADDR 0x{lifter.t_addr:08X}u",
        f"#define {pfx.upper()}PS1_EXE_TEXT_SIZE 0x{lifter.t_size:08X}u",
        f"#define {pfx.upper()}PS1_EXE_SP_INIT 0x{(lifter.sp_base + lifter.sp_off):08X}u",
        "",
        "#ifndef PS1_RECOMP_TYPES_DEFINED",
        "#define PS1_RECOMP_TYPES_DEFINED",
        "typedef void (*Ps1RecompFunc)(Ps1Cpu *cpu);",
        "",
        "typedef struct {",
        "    uint32_t addr;",
        "    Ps1RecompFunc func;",
        "} Ps1FuncEntry;",
        "",
        "static inline uint32_t ps1_lwl(Ps1Cpu *cpu, uint32_t addr, uint32_t cur) {",
        "    uint32_t word = ps1_r32(cpu, addr & ~3u);",
        "    uint32_t shift = (3u - (addr & 3u)) * 8u;",
        "    return (word << shift) | (cur & ((1u << shift) - 1u));",
        "}",
        "",
        "static inline uint32_t ps1_lwr(Ps1Cpu *cpu, uint32_t addr, uint32_t cur) {",
        "    uint32_t word = ps1_r32(cpu, addr & ~3u);",
        "    uint32_t shift = (addr & 3u) * 8u;",
        "    uint32_t mask = (shift == 0u) ? 0u : (0xFFFFFFFFu << (32u - shift));",
        "    return (word >> shift) | (cur & mask);",
        "}",
        "",
        "static inline void ps1_swl(Ps1Cpu *cpu, uint32_t addr, uint32_t val) {",
        "    uint32_t aligned = addr & ~3u;",
        "    uint32_t word = ps1_r32(cpu, aligned);",
        "    uint32_t shift = (3u - (addr & 3u)) * 8u;",
        "    uint32_t mask = (shift == 0u) ? 0u : (0xFFFFFFFFu << (32u - shift));",
        "    ps1_w32(cpu, aligned, (word & mask) | (val >> shift));",
        "}",
        "",
        "static inline void ps1_swr(Ps1Cpu *cpu, uint32_t addr, uint32_t val) {",
        "    uint32_t aligned = addr & ~3u;",
        "    uint32_t word = ps1_r32(cpu, aligned);",
        "    uint32_t shift = (addr & 3u) * 8u;",
        "    ps1_w32(cpu, aligned, (word & ((1u << shift) - 1u)) | (val << shift));",
        "}",
        "#endif /* PS1_RECOMP_TYPES_DEFINED */",
        "",
        f"extern const Ps1FuncEntry ps1_{pfx}recomp_table[];",
        f"extern const uint32_t ps1_{pfx}recomp_table_count;",
        f"Ps1RecompFunc ps1_{pfx}recomp_lookup(uint32_t addr);",
        "",
    ]
    for s, _ in ranges:
        header_lines.append(f"void {pfx}sub_{s:08X}(Ps1Cpu *cpu);")
    header_lines.append("")
    header_lines.append(f"#endif /* {guard} */")
    header_path = out_dir / hdr_name
    header_path.write_text("\n".join(header_lines) + "\n", encoding="utf-8")
    generated_files.append(header_path)

    # 2. Chunked recomp_XX.c files
    for chunk_idx in range(0, len(ranges), FUNCS_PER_CHUNK):
        chunk = ranges[chunk_idx : chunk_idx + FUNCS_PER_CHUNK]
        file_idx = chunk_idx // FUNCS_PER_CHUNK
        c_lines = [
            "/* Auto-generated by tools/lift_mgs.py - DO NOT EDIT */",
            f'#include "{hdr_name}"',
            "",
        ]
        for s, e in chunk:
            c_lines.append(lifter.lift_function(s, e, func_set, data_ptrs))
            c_lines.append("")
        c_path = out_dir / f"recomp_{file_idx:02d}.c"
        c_path.write_text("\n".join(c_lines), encoding="utf-8")
        generated_files.append(c_path)

    # 3. dispatch_table.c
    disp_lines = [
        "/* Auto-generated by tools/lift_mgs.py - DO NOT EDIT */",
        f'#include "{hdr_name}"',
        "",
        f"const Ps1FuncEntry ps1_{pfx}recomp_table[] = {{",
    ]
    for s, _ in ranges:
        disp_lines.append(f"    {{ 0x{s:08X}u, {pfx}sub_{s:08X} }},")
    disp_lines.extend([
        "};",
        "",
        f"const uint32_t ps1_{pfx}recomp_table_count = {len(ranges)}u;",
        "",
        f"Ps1RecompFunc ps1_{pfx}recomp_lookup(uint32_t addr) {{",
        "    uint32_t norm = (addr & 0x1FFFFFFFu) | 0x80000000u;",
        "    uint32_t lo = 0;",
        f"    uint32_t hi = ps1_{pfx}recomp_table_count;",
        "    while (lo < hi) {",
        "        uint32_t mid = lo + ((hi - lo) >> 1);",
        f"        uint32_t maddr = ps1_{pfx}recomp_table[mid].addr;",
        f"        if (maddr == norm) return ps1_{pfx}recomp_table[mid].func;",
        "        if (maddr < norm) lo = mid + 1u;",
        "        else hi = mid;",
        "    }",
        "    return (Ps1RecompFunc)0;",
        "}",
        "",
    ])
    disp_path = out_dir / "dispatch_table.c"
    disp_path.write_text("\n".join(disp_lines), encoding="utf-8")
    generated_files.append(disp_path)
    return generated_files


def main() -> int:
    global TEXT_START, TEXT_END
    parser = argparse.ArgumentParser(description="Lift SLPM_862.47 MIPS R3000A code to C.")
    parser.add_argument("--exe", type=Path, default=Path("assets/disc1/SLPM_862.47"))
    parser.add_argument("--out", type=Path, default=Path("src/recomp"))
    parser.add_argument("--text-start", type=lambda s: int(s, 0), default=TEXT_START)
    parser.add_argument("--text-end", type=lambda s: int(s, 0), default=TEXT_END)
    parser.add_argument("--prefix", type=str, default="")
    args = parser.parse_args()

    TEXT_START = args.text_start
    TEXT_END = args.text_end

    exe_bytes = args.exe.read_bytes()
    lifter = MipsLifter(exe_bytes, prefix=args.prefix)
    ranges, data_ptrs = lifter.discover_functions()
    files = write_outputs(lifter, ranges, data_ptrs, args.out)

    print(f"Lifted {args.exe}:")
    print(f"  Entry PC:         0x{lifter.entry_pc:08X}")
    print(f"  Load addr/size:   0x{lifter.t_addr:08X} / 0x{lifter.t_size:X}")
    print(f"  Functions lifted: {len(ranges)}")
    print(f"  Instructions:     {lifter.total_insns}")
    print(f"  Files generated:  {len(files)} ({args.out})")
    print(f"  Unsupported ops:  {len(lifter.unsupported)}")
    if lifter.unsupported:
        for addr, w in lifter.unsupported[:20]:
            print(f"    0x{addr:08X}: 0x{w:08X}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
