#!/usr/bin/env python3
"""extract_stencils.py - Build-time ELF64 Copy-and-Patch stencil extractor
                         (supports BOTH x86_64 and aarch64).

Parses a relocatable ELF64 .o compiled from stencils_<arch>.ll with:
  llc -mtriple=<arch>-unknown-linux-gnu -relocation-model=pic -code-model=small
      -function-sections -O3 -filetype=obj

Trims trailing unconditional fallthrough jumps (`jmp __vm_hole_fallthrough` on
x86-64, `b __vm_hole_fallthrough` on AArch64) so sequential bytecodes fall
straight through with zero jump overhead, and emits a self-contained C header
for the zero-LLVM runtime stitcher (src/llvmir/src/jit_pass2.inc).
"""
import argparse
import re
import struct
import subprocess
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple

EM_X86_64 = 62
EM_AARCH64 = 183

# ELF64 relocation types
R_X86_64_64 = 1
R_X86_64_PC32 = 2
R_X86_64_PLT32 = 4
R_X86_64_GOTPCREL = 9
R_X86_64_32 = 10
R_X86_64_32S = 11
R_X86_64_GOTPCRELX = 41
R_X86_64_REX_GOTPCRELX = 42

R_AARCH64_ABS64 = 257
R_AARCH64_ADR_PREL_PG_HI21 = 275
R_AARCH64_ADD_ABS_LO12_NC = 277
R_AARCH64_LDST8_ABS_LO12_NC = 278
R_AARCH64_TSTBR14 = 279
R_AARCH64_CONDBR19 = 280
R_AARCH64_JUMP26 = 282
R_AARCH64_CALL26 = 283
R_AARCH64_LDST16_ABS_LO12_NC = 284
R_AARCH64_LDST32_ABS_LO12_NC = 285
R_AARCH64_LDST64_ABS_LO12_NC = 286
R_AARCH64_LDST128_ABS_LO12_NC = 299
R_AARCH64_ADR_GOT_PAGE = 311
R_AARCH64_LD64_GOT_LO12_NC = 312

HOLE_ENUM = {
    "__vm_hole_imm0":                     "HOLE_IMM0",
    "__vm_hole_imm1":                     "HOLE_IMM1",
    "__vm_hole_cur_ip_off":               "HOLE_CUR_IP_OFF",
    "__vm_hole_caller_ip_off":            "HOLE_CALLER_IP_OFF",
    "__vm_hole_target_ip_off":            "HOLE_TARGET_IP_OFF",
    "__vm_hole_lit_off":                  "HOLE_LIT_OFF",
    "__vm_imm_imm0":                      "HOLE_IMM0",
    "__vm_imm_imm1":                      "HOLE_IMM1",
    "__vm_imm_cur_ip_off":                "HOLE_CUR_IP_OFF",
    "__vm_imm_caller_ip_off":             "HOLE_CALLER_IP_OFF",
    "__vm_imm_target_ip_off":             "HOLE_TARGET_IP_OFF",
    "__vm_imm_lit_off":                   "HOLE_LIT_OFF",
    "__vm_hole_pic0":                     "HOLE_PIC0",
    "__vm_hole_self":                     "HOLE_SELF",
    "__vm_hole_next_pc":                  "HOLE_NEXT_PC",
    "__vm_hole_target":                   "HOLE_TARGET",
    "__vm_hole_fallthrough":              "HOLE_FALLTHROUGH",
    "__vm_hole_cold":                     "HOLE_COLD",
    "__vm_hole_thunk_generic_s0":         "HOLE_THUNK_GENERIC_S0",
    "__vm_hole_thunk_generic_s1":         "HOLE_THUNK_GENERIC_S1",
    "__vm_hole_thunk_arith_mixed_s0":     "HOLE_THUNK_ARITH_MIXED_S0",
    "__vm_hole_thunk_arith_mixed_s1":     "HOLE_THUNK_ARITH_MIXED_S1",
    "__vm_hole_thunk_float_box":          "HOLE_THUNK_FLOAT_BOX",
    "__vm_hole_thunk_marry_this_context": "HOLE_THUNK_MARRY_THIS_CONTEXT",
    "__vm_hole_thunk_marry_for_closure":  "HOLE_THUNK_MARRY_FOR_CLOSURE",
    "__vm_hole_thunk_marry_fcl_s0":       "HOLE_THUNK_MARRY_FCL_S0",
    "__vm_hole_thunk_marry_fcl_s1":       "HOLE_THUNK_MARRY_FCL_S1",
    "__vm_hole_thunk_context_ivar":       "HOLE_THUNK_CONTEXT_IVAR",
    "__vm_hole_thunk_overflow":           "HOLE_THUNK_OVERFLOW",
    "__vm_hole_thunk_events":             "HOLE_THUNK_EVENTS",
    "__vm_hole_thunk_return":             "HOLE_THUNK_RETURN",
    "__vm_hole_thunk_caller_return":      "HOLE_THUNK_CALLER_RETURN",
    "__vm_hole_thunk_return_miss":        "HOLE_THUNK_RETURN_MISS",
    "__vm_hole_thunk_pic_miss":           "HOLE_THUNK_PIC_MISS",
    "__vm_hole_thunk_mega_send_0":        "HOLE_THUNK_MEGA_SEND_0",
    "__vm_hole_thunk_mega_send_1":        "HOLE_THUNK_MEGA_SEND_1",
    "__vm_hole_thunk_mega_send_2":        "HOLE_THUNK_MEGA_SEND_2",
    "__vm_hole_send_0":                   "HOLE_SEND_0",
    "__vm_hole_send_1":                   "HOLE_SEND_1",
    "__vm_hole_send_2":                   "HOLE_SEND_2",
    "__vm_hole_send_dyn":                 "HOLE_SEND_DYN",
    "__vm_hole_send_super":               "HOLE_SEND_SUPER",
    "__vm_hole_closure_0":                "HOLE_CLOSURE_0",
    "__vm_hole_closure_1":                "HOLE_CLOSURE_1",
}

GOT_RELOC_TYPES = {
    R_X86_64_GOTPCREL,
    R_X86_64_GOTPCRELX,
    R_X86_64_REX_GOTPCRELX,
    R_AARCH64_ADR_GOT_PAGE,
    R_AARCH64_LD64_GOT_LO12_NC,
}

RELOC_KIND_MAP = {
    R_X86_64_32:                   "RELOC_X64_IMM32",
    R_X86_64_32S:                  "RELOC_X64_IMM32S",
    R_X86_64_PC32:                 "RELOC_X64_PC32",
    R_X86_64_PLT32:                "RELOC_X64_REL32",
    R_X86_64_64:                   "RELOC_X64_ABS64",
    R_AARCH64_JUMP26:              "RELOC_A64_JUMP26",
    R_AARCH64_CALL26:              "RELOC_A64_CALL26",
    R_AARCH64_CONDBR19:            "RELOC_A64_CONDBR19",
    R_AARCH64_TSTBR14:             "RELOC_A64_TSTBR14",
    R_AARCH64_ADR_PREL_PG_HI21:    "RELOC_A64_ADR_HI21",
    R_AARCH64_ADD_ABS_LO12_NC:     "RELOC_A64_ADD_LO12",
    R_AARCH64_LDST8_ABS_LO12_NC:   "RELOC_A64_LDST8_LO12",
    R_AARCH64_LDST16_ABS_LO12_NC:  "RELOC_A64_LDST16_LO12",
    R_AARCH64_LDST32_ABS_LO12_NC:  "RELOC_A64_LDST32_LO12",
    R_AARCH64_LDST64_ABS_LO12_NC:  "RELOC_A64_LDST64_LO12",
    R_AARCH64_LDST128_ABS_LO12_NC: "RELOC_A64_LDST128_LO12",
    R_AARCH64_ABS64:               "RELOC_A64_ABS64",
}

COLD_COMPANION_EXACT = {
    "stencil_send_add_s1",
    "stencil_send_sub_s1",
    "stencil_send_at_s1",
    "stencil_send_at_put_s1",
}


def is_cold_companion_stencil(name: str) -> bool:
    """Cold-tail companion stencils are laid out after the hot body and MUST NEVER
    have trailing HOLE_FALLTHROUGH jumps trimmed (falling through would enter the
    next unrelated cold stencil instead of returning to ins->code_end!)."""
    return (
        name.endswith("_cold")
        or name.endswith("_cold_s0")
        or name.endswith("_cold_s1")
        or name in COLD_COMPANION_EXACT
        or name.startswith("stencil_jit_return_slow_")
        or name.startswith("stencil_jit_return_block_slow_")
        or name.startswith("stencil_jit_cold_fallback_")
    )


def resolve_cold_companion_name(name: str) -> Optional[str]:
    """Single source of truth mapping a stencil with HOLE_COLD to its cold companion stencil."""
    if is_cold_companion_stencil(name):
        return None
    if name.startswith("stencil_jit_prologue_"):
        return "stencil_jit_prologue_cold"
    m = re.match(r"^stencil_send_pic_(special_[012]|[012n])_(?:s[01]|smi_s1)$", name)
    if m:
        return f"stencil_send_pic_{m.group(1)}_cold"
    m = re.match(r"^stencil_send_super_pic_([012])_s[01]$", name)
    if m:
        return f"stencil_send_super_pic_{m.group(1)}_cold"
    if re.match(r"^stencil_(?:pop_store_ivar_(?:[0-7]|u8)|store_ivar_u8|push_lit_var_(?:[0-7]|u8))_s[01]$", name):
        return "stencil_jit_cold_fallback_" + name[-2:]
    if name in (
        "stencil_fused_push_rcvr_send_pic_0_s0",
        "stencil_fused_push_rcvr_send_pic_0_s1",
        "stencil_fused_push_temp_send_pic_0_s0",
        "stencil_fused_push_temp_send_pic_0_s1",
        "stencil_fused_push_ivar_send_pic_0_s0",
        "stencil_fused_push_ivar_send_pic_0_s1",
    ):
        return "stencil_send_pic_0_cold"
    m = re.match(r"^stencil_fused_push_(?:ivar|temp)_ret_top_(na[012n])_s0$", name)
    if m:
        return f"stencil_jit_return_slow_{m.group(1)}"
    m = re.match(r"^(stencil_(?:send|fused)_.+)_fast_(s[01])$", name)
    if m:
        return f"{m.group(1)}_cold_{m.group(2)}"
    m = re.match(r"^stencil_return_(rcvr|true|false|nil|top)_(na[012n])_(s[01])$", name)
    if m:
        kind, na, sk = m.group(1), m.group(2), m.group(3)
        if kind == "top" and sk == "s1":
            return f"stencil_jit_return_slow_s1_{na}"
        return f"stencil_jit_return_slow_{na}"
    m = re.match(r"^stencil_return_(nil|top)_block_(na[012n])_(s[01])$", name)
    if m:
        kind, na, sk = m.group(1), m.group(2), m.group(3)
        if kind == "top" and sk == "s1":
            return f"stencil_jit_return_block_slow_s1_{na}"
        return f"stencil_jit_return_block_slow_{na}"
    if name in (
        "stencil_fused_add_temp_s1",
        "stencil_fused_sub_temp_s1",
        "stencil_fused_le_temp_jfalse_s1",
        "stencil_fused_lt_temp_jfalse_s1",
        "stencil_fused_add_temps_store_s0",
    ):
        return name[:-3] + "_cold_" + name[-2:]
    if name in (
        "stencil_fused_add_one_s0",
        "stencil_fused_add_one_s1",
        "stencil_fused_sub_one_s0",
        "stencil_fused_sub_one_s1",
        "stencil_fused_sub_two_s0",
        "stencil_fused_sub_two_s1",
        "stencil_fused_add_imm_s0",
        "stencil_fused_add_imm_s1",
        "stencil_fused_lt_imm_jfalse_s0",
        "stencil_fused_lt_imm_jfalse_s1",
        "stencil_fused_le_imm_jfalse_s0",
        "stencil_fused_le_imm_jfalse_s1",
        "stencil_fused_add1_temp_store_s0",
        "stencil_fused_sub1_temp_store_s0",
        "stencil_fused_is_nil_jfalse_s0",
        "stencil_fused_is_nil_jfalse_s1",
        "stencil_fused_is_nil_jtrue_s0",
        "stencil_fused_is_nil_jtrue_s1",
        "stencil_fused_dup_is_nil_jfalse_s0",
        "stencil_fused_dup_is_nil_jfalse_s1",
        "stencil_fused_dup_is_nil_jtrue_s0",
        "stencil_fused_dup_is_nil_jtrue_s1",
    ):
        return "stencil_jit_cold_fallback_" + name[-2:]
    return None


@dataclass
class Reloc:
    offset: int
    kind: str
    hole: str
    addend: int


@dataclass
class Stencil:
    name: str
    code: bytes
    relocs: List[Reloc]
    trimmed_fallthrough: bool
    jcc_bad_mask: int = 0


def read_cstr(blob: bytes, off: int) -> str:
    end = blob.index(b"\x00", off)
    return blob[off:end].decode("utf-8")


def _sign_extend(val: int, bits: int) -> int:
    sign = 1 << (bits - 1)
    return (val ^ sign) - sign


def _a64_branch_info(insn: int, off: int) -> Tuple[Optional[str], Optional[int]]:
    """Decode an AArch64 PC-relative branch instruction at byte offset `off`.
    Returns (kind, target_off) where kind is 'B', 'BL', 'BCOND', 'CBZ', 'TBZ', or None."""
    if (insn & 0xFC000000) == 0x14000000:
        return "B", off + (_sign_extend(insn & 0x03FFFFFF, 26) << 2)
    if (insn & 0xFC000000) == 0x94000000:
        return "BL", off + (_sign_extend(insn & 0x03FFFFFF, 26) << 2)
    if (insn & 0xFF000010) == 0x54000000:
        return "BCOND", off + (_sign_extend((insn >> 5) & 0x7FFFF, 19) << 2)
    if (insn & 0x7E000000) == 0x34000000:
        return "CBZ", off + (_sign_extend((insn >> 5) & 0x7FFFF, 19) << 2)
    if (insn & 0x7E000000) == 0x36000000:
        return "TBZ", off + (_sign_extend((insn >> 5) & 0x3FFF, 14) << 2)
    return None, None


def _a64_invert_cond_branch(insn: int) -> Optional[int]:
    if (insn & 0xFF000010) == 0x54000000 and (insn & 0xF) < 14:
        return insn ^ 1
    if (insn & 0x7E000000) == 0x34000000:
        return insn ^ (1 << 24)
    if (insn & 0x7E000000) == 0x36000000:
        return insn ^ (1 << 24)
    return None


def parse_elf64(path: str) -> Tuple[int, List[Stencil]]:
    data = open(path, "rb").read()
    assert data[:4] == b"\x7fELF" and data[4] == 2 and data[5] == 1, "Expected 64-bit little-endian ELF"

    e_machine = struct.unpack_from("<H", data, 18)[0]
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 58)

    sections = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link, sh_info, sh_addralign, sh_entsize = (
            struct.unpack_from("<IIQQQQIIQQ", data, off)
        )
        sections.append({
            "idx": i, "name_off": sh_name, "type": sh_type, "flags": sh_flags,
            "offset": sh_offset, "size": sh_size, "link": sh_link, "info": sh_info,
            "entsize": sh_entsize,
        })

    shstrtab = data[sections[e_shstrndx]["offset"]: sections[e_shstrndx]["offset"] + sections[e_shstrndx]["size"]]
    for s in sections:
        s["name"] = read_cstr(shstrtab, s["name_off"])

    symtab_sec = next(s for s in sections if s["type"] == 2)
    strtab_sec = sections[symtab_sec["link"]]
    strtab = data[strtab_sec["offset"]: strtab_sec["offset"] + strtab_sec["size"]]

    symbols = []
    num_syms = symtab_sec["size"] // symtab_sec["entsize"]
    for i in range(num_syms):
        off = symtab_sec["offset"] + i * symtab_sec["entsize"]
        st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", data, off)
        symbols.append({
            "name": read_cstr(strtab, st_name),
            "shndx": st_shndx,
            "value": st_value,
            "size": st_size,
        })

    # Also locate rodata constant pools if any stencil references .rodata.cst*
    sec_relocs: Dict[int, List[Reloc]] = {}
    for s in sections:
        if s["type"] != 4:
            continue
        target_sec = s["info"]
        target_name = sections[target_sec]["name"]
        if not target_name.startswith(".text.stencil_"):
            continue
        rels: List[Reloc] = []
        n = s["size"] // s["entsize"]
        for i in range(n):
            off = s["offset"] + i * s["entsize"]
            r_offset, r_info, r_addend = struct.unpack_from("<QQq", data, off)
            sym_idx = r_info >> 32
            r_type = r_info & 0xFFFFFFFF
            sym_name = symbols[sym_idx]["name"]
            if sym_name not in HOLE_ENUM:
                raise ValueError(
                    f"Unexpected relocation symbol '{sym_name}' (type={r_type}) in section {target_name}"
                )
            if r_type in GOT_RELOC_TYPES:
                raise ValueError(
                    f"Unsupported GOT relocation (type={r_type}) for '{sym_name}' in section {target_name}; "
                    f"stencils must use dso_local PC-relative addressing without GOT indirection"
                )
            if r_type not in RELOC_KIND_MAP:
                raise ValueError(
                    f"Unsupported relocation type {r_type} for '{sym_name}' in section {target_name}"
                )
            rels.append(Reloc(offset=r_offset, kind=RELOC_KIND_MAP[r_type], hole=HOLE_ENUM[sym_name], addend=r_addend))
        sec_relocs[target_sec] = rels

    stencils: List[Stencil] = []
    for sym in symbols:
        if not sym["name"].startswith("stencil_"):
            continue
        sec = sections[sym["shndx"]]
        code = bytearray(data[sec["offset"] + sym["value"]: sec["offset"] + sym["value"] + sym["size"]])
        rels = sorted(sec_relocs.get(sym["shndx"], []), key=lambda r: r.offset)
        rels = [
            Reloc(r.offset - sym["value"], r.kind, r.hole, r.addend)
            for r in rels
            if sym["value"] <= r.offset < sym["value"] + sym["size"]
        ]

        # Build-time RSB safety guard: verify x86-64 stencils never allocate a C stack frame!
        if e_machine == EM_X86_64 and len(code) > 0:
            starts_push = (0x50 <= code[0] <= 0x57) or (len(code) >= 2 and code[0] == 0x41 and 0x50 <= code[1] <= 0x57)
            starts_sub_rsp = (len(code) >= 3 and code[0] == 0x48 and code[1] in (0x81, 0x83) and code[2] == 0xEC)
            if starts_push or starts_sub_rsp:
                raise ValueError(
                    f"RSB safety violation: x86-64 stencil '{sym['name']}' modifies %rsp at entry ({code[:4].hex()})"
                )

        # Trim trailing unconditional fallthrough jump so sequential stencils fall straight through!
        # NEVER trim cold-tail companion stencils (they must always branch back to ins->code_end).
        # Also invert `jcc __vm_hole_fallthrough; jmp __vm_hole_cold` -> `j!cc __vm_hole_cold`
        # ONLY when no earlier internal branch can target the deleted `jmp __vm_hole_cold`!
        trimmed = False
        allow_trim = not is_cold_companion_stencil(sym["name"])
        if allow_trim and e_machine == EM_X86_64 and rels:
            if (
                len(rels) >= 2
                and rels[-1].hole == "HOLE_COLD"
                and rels[-1].kind == "RELOC_X64_REL32"
                and rels[-1].offset == len(code) - 4
                and code[rels[-1].offset - 1] == 0xE9
                and rels[-2].hole == "HOLE_FALLTHROUGH"
                and rels[-2].kind == "RELOC_X64_REL32"
                and rels[-2].offset == len(code) - 9
                and len(code) >= 11
                and code[rels[-2].offset - 2] == 0x0F
                and 0x80 <= code[rels[-2].offset - 1] <= 0x8F
            ):
                jmp_off = len(code) - 5
                jcc_off = len(code) - 11
                rel_bytes = set()
                for r in rels[:-2]:
                    rlen = 8 if r.kind == "RELOC_X64_ABS64" else 4
                    rel_bytes.update(range(r.offset, r.offset + rlen))
                has_branch_to_jmp = False
                for p in range(jcc_off):
                    if p in rel_bytes:
                        continue
                    b = code[p]
                    if (0x70 <= b <= 0x7F or b == 0xEB) and p + 2 <= jcc_off:
                        disp8 = struct.unpack_from("<b", code, p + 1)[0]
                        if p + 2 + disp8 == jmp_off:
                            has_branch_to_jmp = True
                            break
                    elif b == 0x0F and p + 6 <= jcc_off and 0x80 <= code[p + 1] <= 0x8F:
                        disp32 = struct.unpack_from("<i", code, p + 2)[0]
                        if p + 6 + disp32 == jmp_off:
                            has_branch_to_jmp = True
                            break
                    elif b == 0xE9 and p + 5 <= jcc_off:
                        disp32 = struct.unpack_from("<i", code, p + 1)[0]
                        if p + 5 + disp32 == jmp_off:
                            has_branch_to_jmp = True
                            break
                if not has_branch_to_jmp:
                    code[rels[-2].offset - 1] ^= 1
                    rels[-2] = Reloc(rels[-2].offset, rels[-2].kind, "HOLE_COLD", rels[-2].addend)
                    code = code[: len(code) - 5]
                    rels = rels[:-1]
                    trimmed = True
            else:
                last = rels[-1]
                if (
                    last.hole == "HOLE_FALLTHROUGH"
                    and last.kind == "RELOC_X64_REL32"
                    and last.offset == len(code) - 4
                    and code[last.offset - 1] == 0xE9
                ):
                    code = code[: len(code) - 5]
                    rels = rels[:-1]
                    trimmed = True
        elif allow_trim and e_machine == EM_AARCH64 and rels:
            rel_offs = {r.offset for r in rels}
            # Case 1: trailing `<condbr19> __vm_hole_fallthrough; b __vm_hole_cold`
            # -> invert `<condbr19>` to target HOLE_COLD and trim trailing 4 bytes if nothing targets last 4 bytes.
            # NOTE: never redirect RELOC_A64_TSTBR14 (TBZ/TBNZ, ±32 KB range) to HOLE_COLD, because
            # hot method bodies can be up to 64 KB before the cold tail.
            if (
                len(rels) >= 2
                and len(code) >= 8
                and rels[-1].hole == "HOLE_COLD"
                and rels[-1].kind == "RELOC_A64_JUMP26"
                and rels[-1].offset == len(code) - 4
                and rels[-2].hole == "HOLE_FALLTHROUGH"
                and rels[-2].kind == "RELOC_A64_CONDBR19"
                and rels[-2].offset == len(code) - 8
            ):
                cold_b_off = len(code) - 4
                has_branch_to_cold_b = False
                for p in range(0, len(code) - 8, 4):
                    if p in rel_offs:
                        continue
                    w = struct.unpack_from("<I", code, p)[0]
                    _, tgt = _a64_branch_info(w, p)
                    if tgt == cold_b_off:
                        has_branch_to_cold_b = True
                        break
                w_cond = struct.unpack_from("<I", code, len(code) - 8)[0]
                inv = _a64_invert_cond_branch(w_cond)
                if not has_branch_to_cold_b and inv is not None:
                    struct.pack_into("<I", code, len(code) - 8, inv)
                    rels[-2] = Reloc(rels[-2].offset, rels[-2].kind, "HOLE_COLD", rels[-2].addend)
                    code = code[: len(code) - 4]
                    rels = rels[:-1]
                    trimmed = True
            # Case 2: trailing `b __vm_hole_fallthrough; b __vm_hole_cold`
            # -> redirect earlier internal conditional branches targeting the final `b __vm_hole_cold`
            #    directly to HOLE_COLD (RELOC_A64_CONDBR19, ±1 MB range) ONLY when no TBZ/TBNZ
            #    (±32 KB TSTBR14) or unconditional `b`/`bl` targets it, and trim BOTH trailing 4-byte `b`s!
            elif (
                len(rels) >= 2
                and len(code) >= 8
                and rels[-1].hole == "HOLE_COLD"
                and rels[-1].kind == "RELOC_A64_JUMP26"
                and rels[-1].offset == len(code) - 4
                and rels[-2].hole == "HOLE_FALLTHROUGH"
                and rels[-2].kind == "RELOC_A64_JUMP26"
                and rels[-2].offset == len(code) - 8
            ):
                cold_b_off = len(code) - 4
                redirectable: List[Tuple[int, str]] = []
                blocked = False
                for p in range(0, len(code) - 8, 4):
                    if p in rel_offs:
                        continue
                    w = struct.unpack_from("<I", code, p)[0]
                    kind, tgt = _a64_branch_info(w, p)
                    if tgt == cold_b_off:
                        if kind in ("BCOND", "CBZ"):
                            redirectable.append((p, kind))
                        else:
                            blocked = True
                            break
                if not blocked and redirectable:
                    new_rels = list(rels[:-2])
                    for p, kind in redirectable:
                        w = struct.unpack_from("<I", code, p)[0]
                        struct.pack_into("<I", code, p, w & 0xFF00001F)
                        new_rels.append(Reloc(p, "RELOC_A64_CONDBR19", "HOLE_COLD", 0))
                    new_rels.sort(key=lambda r: r.offset)
                    code = code[: len(code) - 8]
                    rels = new_rels
                    trimmed = True
            # Case 3: trailing `b __vm_hole_fallthrough`
            else:
                last = rels[-1]
                if (
                    last.hole == "HOLE_FALLTHROUGH"
                    and last.kind == "RELOC_A64_JUMP26"
                    and last.offset == len(code) - 4
                ):
                    code = code[: len(code) - 4]
                    rels = rels[:-1]
                    trimmed = True

        stencils.append(Stencil(name=sym["name"], code=bytes(code), relocs=rels, trimmed_fallthrough=trimmed))

    stencils.sort(key=lambda st: st.name)
    return e_machine, stencils


def annotate_x64_jcc_masks(obj_path: str, objdump: str, stencils: List[Stencil]) -> None:
    """Use llvm-objdump to compute exact Intel Cascade Lake / Skylake 32-byte JCC erratum
    forbidden start-alignment masks (jcc_bad_mask) AND enforce the zero-%rsp-mutation RSB invariant."""
    out = subprocess.check_output([objdump, "-d", obj_path], text=True)
    by_name = {st.name: st for st in stencils}
    cur_name: Optional[str] = None
    insns: List[Tuple[int, int, str, str]] = []

    def finalize() -> None:
        if not cur_name or cur_name not in by_name:
            return
        st = by_name[cur_name]
        sz = len(st.code)
        mask = 0
        for i, (addr, length, mnem, line) in enumerate(insns):
            if addr >= sz:
                break
            # Exact build-time RSB invariant check across every instruction:
            if ("%rsp" in line and "movq\t%rsp" not in line) or mnem in (
                "pushq", "pushl", "popq", "popl", "leaveq", "leave", "enter", "enterq"
            ):
                raise ValueError(
                    f"RSB safety violation in x86-64 stencil '{cur_name}': {line.strip()}"
                )
            if mnem.startswith("j") or mnem.startswith("call") or mnem.startswith("ret"):
                start = addr
                if mnem.startswith("j") and mnem != "jmp" and i > 0:
                    paddr, _, pmnem, _ = insns[i - 1]
                    if any(pmnem.startswith(k) for k in ("cmp", "test", "add", "sub", "and", "dec", "inc")):
                        start = paddr
                end = addr + length
                for align in range(32):
                    a, b = align + start, align + end
                    if (b & 31) == 0 or (a >> 5) != ((b - 1) >> 5):
                        mask |= (1 << align)
        st.jcc_bad_mask = mask

    sym_re = re.compile(r"^[0-9a-f]+ <(stencil_[^>]+)>:")
    ins_re = re.compile(r"^\s+([0-9a-f]+):\s+((?:[0-9a-f]{2} )+)\s*(\S+)")
    for line in out.splitlines():
        ms = sym_re.match(line)
        if ms:
            finalize()
            cur_name = ms.group(1)
            insns = []
            continue
        mi = ins_re.match(line)
        if mi and cur_name:
            addr = int(mi.group(1), 16)
            length = len(mi.group(2).split())
            mnem = mi.group(3)
            insns.append((addr, length, mnem, line))
    finalize()


def verify_a64_stencils(obj_path: str, objdump: str, stencils: List[Stencil]) -> None:
    """Build-time AArch64 RSB / sp / x30 / x18 safety verifier across ALL extracted stencils:
    1. Across ALL stencils: ZERO reads/writes of x18/w18 (Darwin platform register safety).
    2. For non-return stencils: ZERO `ret*` instructions.
    3. For non-send_pic stencils: ZERO sp/wsp mutations (reading `mov xN, sp` is allowed)
       and ZERO x30/lr touches or bl/blr calls.
    4. For send_pic* stencils:
       - `str x30, [sp, #-0x10]!`, `blr x16`, and `ldr x30, [sp], #0x10` appear as a
         single balanced sequence with `ldr x30` IMMEDIATELY following `blr x16` (`l_i == b_i + 1`).
       - `str x30, [sp, #-0x10]!` is strictly AFTER the PIC miss branch (no HOLE_COLD
         branch relocation or miss-path branch may occur at or after `str x30`).
       - For hot (non-`_cold`) send_pic* stencils: `ldr x30, [sp], #0x10` MUST be the
         very last instruction (`addr + 4 == len(st.code)`) so ReturnMap's `code_end`
         skips `ldr x30` while hardware `ret` executes it and falls straight through."""
    out = subprocess.check_output([objdump, "-d", obj_path], text=True)
    by_name = {st.name: st for st in stencils}
    cur_name: Optional[str] = None
    insns: List[Tuple[int, str, str, str]] = []

    x18_re = re.compile(r"\b[xw]18\b")
    x29_re = re.compile(r"\b(?:[xw]29|fp)\b")
    x30_re = re.compile(r"\b(?:[xw]30|lr)\b")
    sp_re = re.compile(r"\bw?sp\b")
    mov_from_sp_re = re.compile(r"^x\d+,\s*sp$")
    str_x30_re = re.compile(r"^(?:x30|lr),\s*\[sp,\s*#-(?:0x10|16)\]!$")
    ldr_x30_re = re.compile(r"^(?:x30|lr),\s*\[sp\],\s*#(?:0x10|16)$")
    branch_tgt_re = re.compile(r"\b0x([0-9a-f]+)\b")

    def is_cond_branch(mnem: str) -> bool:
        return mnem.startswith("b.") or mnem in ("cbz", "cbnz", "tbz", "tbnz")

    def is_any_branch(mnem: str) -> bool:
        return mnem == "b" or is_cond_branch(mnem)

    def finalize() -> None:
        if not cur_name or cur_name not in by_name:
            return
        st = by_name[cur_name]
        sz = len(st.code)
        is_pic = (
            cur_name.startswith("stencil_send_pic")
            or bool(re.match(r"^stencil_send_super_pic_[012]_s[01]$", cur_name))
            or cur_name.startswith("stencil_fused_push_rcvr_send_pic")
            or cur_name.startswith("stencil_fused_push_temp_send_pic")
            or cur_name.startswith("stencil_fused_push_ivar_send_pic")
            or cur_name in (
                "stencil_send_at_cold_s1",
                "stencil_send_at_put_cold_s1",
                "stencil_send_at_put_pop_cold_s1",
                "stencil_send_size_cold_s0",
                "stencil_send_size_cold_s1",
                "stencil_send_eq_cold_s0",
                "stencil_send_eq_cold_s1",
                "stencil_fused_eq_jfalse_cold_s0",
                "stencil_fused_eq_jfalse_cold_s1",
                "stencil_fused_eq_jtrue_cold_s0",
                "stencil_fused_eq_jtrue_cold_s1",
                "stencil_send_ne_cold_s0",
                "stencil_send_ne_cold_s1",
                "stencil_fused_ne_jfalse_cold_s0",
                "stencil_fused_ne_jfalse_cold_s1",
                "stencil_fused_ne_jtrue_cold_s0",
                "stencil_fused_ne_jtrue_cold_s1",
                "stencil_send_add_cold_s1",
                "stencil_send_sub_cold_s1",
                "stencil_send_mul_cold_s1",
                "stencil_fused_add_temp_cold_s1",
                "stencil_fused_sub_temp_cold_s1",
            )
        )
        is_ret_st = cur_name.startswith("stencil_return_") or "_ret_top" in cur_name

        str_x30_idxs: List[int] = []
        ldr_x30_idxs: List[int] = []
        blr_idxs: List[int] = []
        first_cond_idx: Optional[int] = None
        active_insns = [item for item in insns if item[0] < sz]

        for idx, (addr, mnem, ops, line) in enumerate(active_insns):
            if x18_re.search(ops):
                raise ValueError(
                    f"Darwin x18 safety violation in AArch64 stencil '{cur_name}': {line.strip()}"
                )
            if x29_re.search(ops):
                raise ValueError(
                    f"AArch64 x29 frame-pointer violation in stencil '{cur_name}': {line.strip()}"
                )
            if not is_ret_st and mnem.startswith("ret"):
                raise ValueError(
                    f"RSB safety violation: non-return AArch64 stencil '{cur_name}' executes {mnem}: {line.strip()}"
                )
            if first_cond_idx is None and is_cond_branch(mnem):
                first_cond_idx = idx
            if not is_pic:
                if mnem in ("bl", "blr"):
                    raise ValueError(
                        f"RSB safety violation: non-send_pic AArch64 stencil '{cur_name}' calls {mnem}: {line.strip()}"
                    )
                if x30_re.search(ops):
                    raise ValueError(
                        f"RSB safety violation: non-send_pic AArch64 stencil '{cur_name}' touches x30: {line.strip()}"
                    )
                if sp_re.search(ops):
                    if not (mnem == "mov" and mov_from_sp_re.match(ops)):
                        raise ValueError(
                            f"RSB safety violation: non-send_pic AArch64 stencil '{cur_name}' mutates sp: {line.strip()}"
                        )
            else:
                if mnem == "bl":
                    raise ValueError(
                        f"RSB safety violation: send_pic AArch64 stencil '{cur_name}' uses bl: {line.strip()}"
                    )
                if mnem == "blr":
                    if ops != "x16":
                        raise ValueError(
                            f"RSB safety violation: send_pic AArch64 stencil '{cur_name}' blr must use x16, got '{ops}': {line.strip()}"
                        )
                    blr_idxs.append(idx)
                elif mnem == "str" and str_x30_re.match(ops):
                    str_x30_idxs.append(idx)
                elif mnem == "ldr" and ldr_x30_re.match(ops):
                    ldr_x30_idxs.append(idx)
                elif sp_re.search(ops) or x30_re.search(ops):
                    raise ValueError(
                        f"RSB safety violation: unexpected sp/x30 touch in AArch64 send_pic stencil '{cur_name}': {line.strip()}"
                    )

        if is_pic:
            if len(blr_idxs) != 1 or len(str_x30_idxs) != 1 or len(ldr_x30_idxs) != 1:
                raise ValueError(
                    f"RSB safety violation in AArch64 stencil '{cur_name}': expected exactly 1 str_x30 / blr / ldr_x30, "
                    f"got str={str_x30_idxs}, blr={blr_idxs}, ldr={ldr_x30_idxs}"
                )
            s_i, b_i, l_i = str_x30_idxs[0], blr_idxs[0], ldr_x30_idxs[0]
            if not (s_i < b_i and l_i == b_i + 1):
                raise ValueError(
                    f"RSB safety violation in AArch64 stencil '{cur_name}': expected str_x30 < blr and ldr_x30 == blr+1, "
                    f"got str={s_i}, blr={b_i}, ldr={l_i}"
                )
            s_addr = active_insns[s_i][0]
            l_addr = active_insns[l_i][0]
            if first_cond_idx is None or s_i <= first_cond_idx:
                raise ValueError(
                    f"RSB shrink-wrap violation in AArch64 stencil '{cur_name}': str x30 at insn {s_i} "
                    f"is NOT strictly after PIC check branch (first_cond={first_cond_idx})"
                )

            cold_rel_offs = {r.offset for r in st.relocs if r.hole == "HOLE_COLD"}
            # Ensure NO HOLE_COLD branch relocation occurs at or after s_addr
            if any(off >= s_addr for off in cold_rel_offs):
                raise ValueError(
                    f"RSB shrink-wrap violation in AArch64 stencil '{cur_name}': HOLE_COLD branch at/after str x30 ({hex(s_addr)})"
                )
            # Ensure NO branch inside [s_addr, l_addr] escapes to cold/miss code!
            for addr, mnem, ops, line in active_insns[s_i : l_i + 1]:
                if is_any_branch(mnem):
                    raise ValueError(
                        f"RSB shrink-wrap violation in AArch64 stencil '{cur_name}': branch inside [str x30..ldr x30]: {line.strip()}"
                    )

            if not (cur_name.endswith("_cold") or "_cold_s" in cur_name):
                # Hot send_pic*: must have a HOLE_COLD miss branch strictly before str x30,
                # and ldr x30 MUST be the final instruction so ReturnMap's code_end skips it!
                if not any(off < s_addr for off in cold_rel_offs):
                    raise ValueError(
                        f"RSB shrink-wrap violation in hot AArch64 stencil '{cur_name}': missing HOLE_COLD miss branch before str x30"
                    )
                if l_addr + 4 != sz:
                    raise ValueError(
                        f"RSB ReturnMap violation in hot AArch64 stencil '{cur_name}': ldr x30 at {hex(l_addr)} "
                        f"is not final instruction (size={sz})"
                    )
            else:
                # Cold send_pic*_cold / send_*_cold_s*: must have a conditional branch
                # strictly before str x30 bypassing [s_addr, l_addr] to a miss/fallback block
                # (placed either after l_addr or in an earlier exiting block before s_addr)!
                has_miss_br = False
                for addr, mnem, ops, _ in active_insns[:s_i]:
                    if is_cond_branch(mnem):
                        m = branch_tgt_re.search(ops)
                        if m:
                            tgt = int(m.group(1), 16)
                            if tgt > l_addr:
                                has_miss_br = True
                                break
                            if tgt < s_addr and any(
                                m2 in ("b", "br") for a2, m2, _, _ in active_insns if tgt <= a2 < s_addr
                            ):
                                has_miss_br = True
                                break
                if not has_miss_br:
                    raise ValueError(
                        f"RSB shrink-wrap violation in cold AArch64 stencil '{cur_name}': missing miss/fallback branch before str x30"
                    )

    sym_re = re.compile(r"^[0-9a-f]+ <(stencil_[^>]+)>:")
    ins_re = re.compile(r"^\s+([0-9a-f]+):\s+[0-9a-f]{8}\s+(\S+)(?:\s+(.*))?$")
    for line in out.splitlines():
        ms = sym_re.match(line)
        if ms:
            finalize()
            cur_name = ms.group(1)
            insns = []
            continue
        mi = ins_re.match(line)
        if mi and cur_name:
            addr = int(mi.group(1), 16)
            mnem = mi.group(2)
            ops = (mi.group(3) or "").split("//", 1)[0].strip()
            insns.append((addr, mnem, ops, line))
    finalize()


def emit_header(e_machine: int, stencils: List[Stencil], arch: str) -> str:
    guard = f"PHARO_LLVMIR_STENCILS_{arch.upper()}_H"
    hole_names = list(dict.fromkeys(HOLE_ENUM.values()))
    out = [
        f"/* Auto-generated by src/llvmir/tools/extract_stencils.py for {arch} (ELF e_machine={e_machine}) */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "#ifndef PHARO_LLVMIR_STENCIL_TYPES_DEFINED",
        "#define PHARO_LLVMIR_STENCIL_TYPES_DEFINED",
        "typedef enum {",
    ]
    for i, hn in enumerate(hole_names):
        comma = "," if i < len(hole_names) - 1 else ""
        out.append(f"    {hn} = {i}{comma}")
    out.extend([
        "} LLVMIRStencilHoleKind;",
        "",
        "typedef enum {",
        "    RELOC_X64_IMM32 = 0,",
        "    RELOC_X64_IMM32S,",
        "    RELOC_X64_PC32,",
        "    RELOC_X64_REL32,",
        "    RELOC_X64_GOT_PC32,",
        "    RELOC_X64_ABS64,",
        "    RELOC_A64_JUMP26,",
        "    RELOC_A64_CALL26,",
        "    RELOC_A64_CONDBR19,",
        "    RELOC_A64_TSTBR14,",
        "    RELOC_A64_ADR_HI21,",
        "    RELOC_A64_ADD_LO12,",
        "    RELOC_A64_LDST8_LO12,",
        "    RELOC_A64_LDST16_LO12,",
        "    RELOC_A64_LDST32_LO12,",
        "    RELOC_A64_LDST64_LO12,",
        "    RELOC_A64_LDST128_LO12,",
        "    RELOC_A64_GOT_PAGE,",
        "    RELOC_A64_GOT_LO12,",
        "    RELOC_A64_ABS64",
        "} LLVMIRStencilRelocKind;",
        "",
        "typedef struct {",
        "    uint16_t               offset;",
        "    LLVMIRStencilRelocKind kind;",
        "    LLVMIRStencilHoleKind  hole;",
        "    int32_t                addend;",
        "} LLVMIRStencilReloc;",
        "",
        "typedef struct {",
        "    const char               *name;",
        "    const uint8_t            *code;",
        "    uint16_t                  size;",
        "    uint16_t                  num_relocs;",
        "    const LLVMIRStencilReloc *relocs;",
        "    uint32_t                  jcc_bad_mask;",
        "    uint16_t                  cold_companion;",
        "} LLVMIRStencilDesc;",
        "#endif",
        "",
    ])

    for st in stencils:
        empty_pad = "0x1f, 0x20, 0x03, 0xd5" if arch == "aarch64" else "0x90"
        hex_bytes = ", ".join(f"0x{b:02x}" for b in st.code) if st.code else empty_pad
        out.append(f"static const uint8_t llvmir_{arch}_{st.name}_code[] = {{ {hex_bytes} }};")
        if st.relocs:
            rel_items = ", ".join(
                f"{{ {r.offset}, {r.kind}, {r.hole}, {r.addend} }}" for r in st.relocs
            )
            out.append(f"static const LLVMIRStencilReloc llvmir_{arch}_{st.name}_relocs[] = {{ {rel_items} }};")

    out.append("")
    out.append(f"enum LLVMIRStencilId_{arch} {{")
    for idx, st in enumerate(stencils):
        out.append(f"    ST_{arch.upper()}_{st.name.upper()} = {idx},")
    out.append(f"    ST_{arch.upper()}_COUNT = {len(stencils)}")
    out.append("};")
    out.append("")
    name_to_idx = {st.name: idx for idx, st in enumerate(stencils)}
    out.append(f"static const LLVMIRStencilDesc llvmir_{arch}_stencils[{len(stencils)}] = {{")
    for st in stencils:
        rptr = f"llvmir_{arch}_{st.name}_relocs" if st.relocs else "NULL"
        comp_name = resolve_cold_companion_name(st.name)
        if comp_name is not None:
            if comp_name not in name_to_idx:
                raise ValueError(
                    f"Cold companion '{comp_name}' for stencil '{st.name}' not found in extracted ELF object"
                )
            comp_expr = f"ST_{arch.upper()}_{comp_name.upper()}"
        else:
            comp_expr = "0xFFFFU"
        out.append(
            f'    {{ "{st.name}", llvmir_{arch}_{st.name}_code, {len(st.code)}, {len(st.relocs)}, {rptr}, 0x{st.jcc_bad_mask:08x}U, {comp_expr} }},'
        )
    out.append("};")
    out.append("")
    out.append("/* Arch-neutral stencil aliases for DRY runtime stitcher (jit_pass2.inc) */")
    out.append("#ifndef PHARO_LLVMIR_STENCIL_ALIASES_DEFINED")
    out.append("#define PHARO_LLVMIR_STENCIL_ALIASES_DEFINED")
    for st in stencils:
        out.append(f"#define ST_{st.name.upper()} ST_{arch.upper()}_{st.name.upper()}")
    out.append(f"#define ST_COUNT ST_{arch.upper()}_COUNT")
    out.append(f"#define llvmir_stencils llvmir_{arch}_stencils")
    out.append("#endif")
    out.append("")
    out.append(f"#endif /* {guard} */")
    return "\n".join(out) + "\n"


def main() -> None:
    ap = argparse.ArgumentParser(description="Extract ELF64 Copy-and-Patch stencils into a C header")
    ap.add_argument("obj_file")
    ap.add_argument("--arch", choices=["x86_64", "aarch64"], required=True)
    ap.add_argument("--objdump", default=None, help="Optional llvm-objdump path for x86-64 JCC-erratum alignment masks")
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    e_machine, stencils = parse_elf64(args.obj_file)
    if args.arch == "x86_64" and e_machine == EM_X86_64 and args.objdump:
        annotate_x64_jcc_masks(args.obj_file, args.objdump, stencils)
    elif args.arch == "aarch64" and e_machine == EM_AARCH64 and args.objdump:
        verify_a64_stencils(args.obj_file, args.objdump, stencils)
    hdr = emit_header(e_machine, stencils, args.arch)
    try:
        prev = open(args.output, "r", encoding="utf-8").read()
    except OSError:
        prev = None
    if prev != hdr:
        with open(args.output, "w", encoding="utf-8") as f:
            f.write(hdr)

    total_bytes = sum(len(s.code) for s in stencils)
    trimmed_cnt = sum(1 for s in stencils if s.trimmed_fallthrough)
    print(
        f"extract_stencils [{args.arch}]: {len(stencils)} stencils, "
        f"{total_bytes} bytes total, {trimmed_cnt} trailing fallthrough jmps trimmed -> {args.output}"
    )


if __name__ == "__main__":
    main()
