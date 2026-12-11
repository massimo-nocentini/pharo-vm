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
R_AARCH64_JUMP26 = 282
R_AARCH64_CALL26 = 283
R_AARCH64_LDST32_ABS_LO12_NC = 285
R_AARCH64_LDST64_ABS_LO12_NC = 286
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
    "__vm_hole_thunk_context_ivar":       "HOLE_THUNK_CONTEXT_IVAR",
    "__vm_hole_thunk_overflow":           "HOLE_THUNK_OVERFLOW",
    "__vm_hole_thunk_events":             "HOLE_THUNK_EVENTS",
    "__vm_hole_thunk_return":             "HOLE_THUNK_RETURN",
    "__vm_hole_thunk_caller_return":      "HOLE_THUNK_CALLER_RETURN",
    "__vm_hole_thunk_return_miss":        "HOLE_THUNK_RETURN_MISS",
    "__vm_hole_thunk_pic_miss":           "HOLE_THUNK_PIC_MISS",
    "__vm_hole_send_0":                   "HOLE_SEND_0",
    "__vm_hole_send_1":                   "HOLE_SEND_1",
    "__vm_hole_send_2":                   "HOLE_SEND_2",
    "__vm_hole_send_dyn":                 "HOLE_SEND_DYN",
    "__vm_hole_send_super":               "HOLE_SEND_SUPER",
    "__vm_hole_closure_0":                "HOLE_CLOSURE_0",
    "__vm_hole_closure_1":                "HOLE_CLOSURE_1",
}

RELOC_KIND_MAP = {
    R_X86_64_32:                  "RELOC_X64_IMM32",
    R_X86_64_32S:                 "RELOC_X64_IMM32S",
    R_X86_64_PC32:                "RELOC_X64_PC32",
    R_X86_64_PLT32:               "RELOC_X64_REL32",
    R_X86_64_GOTPCREL:            "RELOC_X64_GOT_PC32",
    R_X86_64_GOTPCRELX:           "RELOC_X64_GOT_PC32",
    R_X86_64_REX_GOTPCRELX:       "RELOC_X64_GOT_PC32",
    R_X86_64_64:                  "RELOC_X64_ABS64",
    R_AARCH64_JUMP26:             "RELOC_A64_JUMP26",
    R_AARCH64_CALL26:             "RELOC_A64_CALL26",
    R_AARCH64_ADR_PREL_PG_HI21:   "RELOC_A64_ADR_HI21",
    R_AARCH64_ADD_ABS_LO12_NC:    "RELOC_A64_ADD_LO12",
    R_AARCH64_LDST32_ABS_LO12_NC: "RELOC_A64_LDST32_LO12",
    R_AARCH64_LDST64_ABS_LO12_NC: "RELOC_A64_LDST64_LO12",
    R_AARCH64_ADR_GOT_PAGE:       "RELOC_A64_GOT_PAGE",
    R_AARCH64_LD64_GOT_LO12_NC:   "RELOC_A64_GOT_LO12",
    R_AARCH64_ABS64:              "RELOC_A64_ABS64",
}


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
        # Also invert `jcc __vm_hole_fallthrough; jmp __vm_hole_cold` -> `j!cc __vm_hole_cold`
        # ONLY when no earlier internal branch can target the deleted `jmp __vm_hole_cold`!
        trimmed = False
        if e_machine == EM_X86_64 and rels:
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
        elif e_machine == EM_AARCH64 and rels:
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
        "    RELOC_A64_ADR_HI21,",
        "    RELOC_A64_ADD_LO12,",
        "    RELOC_A64_LDST32_LO12,",
        "    RELOC_A64_LDST64_LO12,",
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
        "} LLVMIRStencilDesc;",
        "#endif",
        "",
    ])

    for st in stencils:
        hex_bytes = ", ".join(f"0x{b:02x}" for b in st.code) if st.code else "0x90"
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
    out.append(f"static const LLVMIRStencilDesc llvmir_{arch}_stencils[{len(stencils)}] = {{")
    for st in stencils:
        rptr = f"llvmir_{arch}_{st.name}_relocs" if st.relocs else "NULL"
        out.append(
            f'    {{ "{st.name}", llvmir_{arch}_{st.name}_code, {len(st.code)}, {len(st.relocs)}, {rptr}, 0x{st.jcc_bad_mask:08x}U }},'
        )
    out.append("};")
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
