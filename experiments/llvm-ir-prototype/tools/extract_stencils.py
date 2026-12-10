#!/usr/bin/env python3
"""extract_stencils.py - ELF64 Copy-and-Patch stencil extractor (x86-64 & AArch64).

Parses a relocatable ELF64 .o produced by `llc -relocation-model=static -code-model=small -O3`
(with `-function-sections`), trims the trailing fallthrough `jmp __vm_hole_fallthrough`
(so sequential bytecodes execute straight through with zero jump overhead), and emits a
self-contained C header with byte arrays + relocation descriptors for the zero-LLVM runtime
stitcher (`src/jit_stitcher.c`).

Supports BOTH x86-64 (EM_X86_64 = 62) and AArch64 (EM_AARCH64 = 183).
"""

import argparse
import struct
from dataclasses import dataclass
from typing import Dict, List, Tuple

EM_X86_64 = 62
EM_AARCH64 = 183

# ELF64 relocation type IDs
R_X86_64_64 = 1
R_X86_64_PC32 = 2
R_X86_64_PLT32 = 4
R_X86_64_GOTPCREL = 9
R_X86_64_32 = 10
R_X86_64_32S = 11
R_X86_64_GOTPCRELX = 41
R_X86_64_REX_GOTPCRELX = 42

R_AARCH64_CALL26 = 283
R_AARCH64_JUMP26 = 282
R_AARCH64_ADR_PREL_PG_HI21 = 275
R_AARCH64_ADD_ABS_LO12_NC = 277
R_AARCH64_LDST32_ABS_LO12_NC = 285
R_AARCH64_LDST64_ABS_LO12_NC = 286
R_AARCH64_ADR_GOT_PAGE = 311
R_AARCH64_LD64_GOT_LO12_NC = 312
R_AARCH64_ABS64 = 257

HOLE_ENUM = {
    "__vm_hole_imm0":           "HOLE_IMM0",
    "__vm_hole_lit0":           "HOLE_LIT0",
    "__vm_hole_ic0":            "HOLE_IC0",
    "__vm_hole_sel0":           "HOLE_SEL0",
    "__vm_hole_resume":         "HOLE_RESUME",
    "__vm_hole_next_ip":        "HOLE_NEXT_IP",
    "__vm_hole_cur_ip":         "HOLE_CUR_IP",
    "__vm_hole_target":         "HOLE_TARGET",
    "__vm_hole_fallthrough":    "HOLE_FALLTHROUGH",
    "__vm_hole_vm_slow_add":    "HOLE_HELPER_SLOW_ADD",
    "__vm_hole_vm_slow_sub":    "HOLE_HELPER_SLOW_SUB",
    "__vm_hole_vm_slow_mul":    "HOLE_HELPER_SLOW_MUL",
    "__vm_hole_vm_slow_at":     "HOLE_HELPER_SLOW_AT",
    "__vm_hole_vm_slow_at_put": "HOLE_HELPER_SLOW_AT_PUT",
    "__vm_hole_vm_safepoint":   "HOLE_HELPER_SAFEPOINT",
    "__vm_hole_vm_ic_miss":     "HOLE_HELPER_IC_MISS",
}

RELOC_KIND_MAP = {
    R_X86_64_32:            "RELOC_X64_IMM32",
    R_X86_64_32S:           "RELOC_X64_IMM32S",
    R_X86_64_PC32:          "RELOC_X64_PC32",
    R_X86_64_PLT32:         "RELOC_X64_REL32",
    R_X86_64_GOTPCREL:      "RELOC_X64_GOT_PC32",
    R_X86_64_GOTPCRELX:     "RELOC_X64_GOT_PC32",
    R_X86_64_REX_GOTPCRELX: "RELOC_X64_GOT_PC32",
    R_X86_64_64:            "RELOC_X64_ABS64",
    # AArch64 relocation kinds (emitted into stencils_aarch64.h to demonstrate multi-ISA extraction)
    R_AARCH64_JUMP26:            "RELOC_A64_JUMP26",
    R_AARCH64_CALL26:            "RELOC_A64_CALL26",
    R_AARCH64_ADR_PREL_PG_HI21:  "RELOC_A64_ADR_HI21",
    R_AARCH64_ADD_ABS_LO12_NC:   "RELOC_A64_ADD_LO12",
    R_AARCH64_LDST32_ABS_LO12_NC:"RELOC_A64_LDST32_LO12",
    R_AARCH64_LDST64_ABS_LO12_NC:"RELOC_A64_LDST64_LO12",
    R_AARCH64_ADR_GOT_PAGE:      "RELOC_A64_GOT_PAGE",
    R_AARCH64_LD64_GOT_LO12_NC:  "RELOC_A64_GOT_LO12",
    R_AARCH64_ABS64:             "RELOC_A64_ABS64",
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

    # Locate symtab (SHT_SYMTAB = 2)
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

    # Map section index -> list of RELA relocations (SHT_RELA = 4)
    sec_relocs: Dict[int, List[Reloc]] = {}
    for s in sections:
        if s["type"] != 4:
            continue
        target_sec = s["info"]
        rels: List[Reloc] = []
        n = s["size"] // s["entsize"]
        for i in range(n):
            off = s["offset"] + i * s["entsize"]
            r_offset, r_info, r_addend = struct.unpack_from("<QQq", data, off)
            sym_idx = r_info >> 32
            r_type = r_info & 0xFFFFFFFF
            sym_name = symbols[sym_idx]["name"]
            if sym_name not in HOLE_ENUM:
                raise ValueError(f"Unexpected relocation symbol '{sym_name}' (type={r_type}) in section {sections[target_sec]['name']}")
            if r_type not in RELOC_KIND_MAP:
                raise ValueError(f"Unsupported relocation type {r_type} for {sym_name} in {sections[target_sec]['name']}")
            rels.append(Reloc(offset=r_offset, kind=RELOC_KIND_MAP[r_type], hole=HOLE_ENUM[sym_name], addend=r_addend))
        sec_relocs[target_sec] = rels

    stencils: List[Stencil] = []
    for sym in symbols:
        if not sym["name"].startswith("stencil_"):
            continue
        sec = sections[sym["shndx"]]
        code = bytearray(data[sec["offset"] + sym["value"]: sec["offset"] + sym["value"] + sym["size"]])
        rels = sorted(sec_relocs.get(sym["shndx"], []), key=lambda r: r.offset)
        # Adjust offsets relative to sym["value"]
        rels = [Reloc(r.offset - sym["value"], r.kind, r.hole, r.addend) for r in rels
                if sym["value"] <= r.offset < sym["value"] + sym["size"]]

        # Trim trailing unconditional fallthrough jump so sequential stencils fall straight through!
        trimmed = False
        if e_machine == EM_X86_64 and rels:
            last = rels[-1]
            if (last.hole == "HOLE_FALLTHROUGH" and last.kind == "RELOC_X64_REL32"
                    and last.offset == len(code) - 4 and code[last.offset - 1] == 0xE9):
                code = code[:len(code) - 5]
                rels = rels[:-1]
                trimmed = True
        elif e_machine == EM_AARCH64 and rels:
            last = rels[-1]
            if (last.hole == "HOLE_FALLTHROUGH" and last.kind == "RELOC_A64_JUMP26"
                    and last.offset == len(code) - 4):
                code = code[:len(code) - 4]
                rels = rels[:-1]
                trimmed = True

        stencils.append(Stencil(name=sym["name"], code=bytes(code), relocs=rels, trimmed_fallthrough=trimmed))

    stencils.sort(key=lambda st: st.name)
    return e_machine, stencils


def emit_header(e_machine: int, stencils: List[Stencil], arch: str) -> str:
    guard = f"PHARO_LLVM_PROTO_STENCILS_{arch.upper()}_H"
    out = [
        f"/* Auto-generated by tools/extract_stencils.py for {arch} (ELF e_machine={e_machine}) */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "#ifndef PHARO_STENCIL_TYPES_DEFINED",
        "#define PHARO_STENCIL_TYPES_DEFINED",
        "typedef enum {",
        "    HOLE_IMM0 = 0,",
        "    HOLE_LIT0,",
        "    HOLE_IC0,",
        "    HOLE_SEL0,",
        "    HOLE_RESUME,",
        "    HOLE_NEXT_IP,",
        "    HOLE_CUR_IP,",
        "    HOLE_TARGET,",
        "    HOLE_FALLTHROUGH,",
        "    HOLE_HELPER_SLOW_ADD,",
        "    HOLE_HELPER_SLOW_SUB,",
        "    HOLE_HELPER_SLOW_MUL,",
        "    HOLE_HELPER_SLOW_AT,",
        "    HOLE_HELPER_SLOW_AT_PUT,",
        "    HOLE_HELPER_SAFEPOINT,",
        "    HOLE_HELPER_IC_MISS",
        "} StencilHoleKind;",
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
        "} StencilRelocKind;",
        "",
        "typedef struct {",
        "    uint16_t         offset;",
        "    StencilRelocKind kind;",
        "    StencilHoleKind  hole;",
        "    int32_t          addend;",
        "} StencilReloc;",
        "",
        "typedef struct {",
        "    const char         *name;",
        "    const uint8_t      *code;",
        "    uint16_t            size;",
        "    uint16_t            num_relocs;",
        "    const StencilReloc *relocs;",
        "} StencilDesc;",
        "#endif",
        "",
    ]

    for st in stencils:
        hex_bytes = ", ".join(f"0x{b:02x}" for b in st.code) if st.code else "0x90"
        out.append(f"static const uint8_t {arch}_{st.name}_code[] = {{ {hex_bytes} }};")
        if st.relocs:
            rel_items = ", ".join(
                f"{{ {r.offset}, {r.kind}, {r.hole}, {r.addend} }}" for r in st.relocs
            )
            out.append(f"static const StencilReloc {arch}_{st.name}_relocs[] = {{ {rel_items} }};")

    out.append("")
    out.append(f"enum StencilId_{arch} {{")
    for idx, st in enumerate(stencils):
        out.append(f"    ST_{arch.upper()}_{st.name.upper()} = {idx},")
    out.append(f"    ST_{arch.upper()}_COUNT = {len(stencils)}")
    out.append("};")
    out.append("")
    out.append(f"static const StencilDesc {arch}_stencils[{len(stencils)}] = {{")
    for st in stencils:
        rptr = f"{arch}_{st.name}_relocs" if st.relocs else "NULL"
        out.append(
            f'    {{ "{st.name}", {arch}_{st.name}_code, {len(st.code)}, {len(st.relocs)}, {rptr} }},'
        )
    out.append("};")
    out.append("")
    out.append(f"#endif /* {guard} */")
    return "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("obj_file")
    ap.add_argument("--arch", choices=["x86_64", "aarch64"], required=True)
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    e_machine, stencils = parse_elf64(args.obj_file)
    hdr = emit_header(e_machine, stencils, args.arch)
    with open(args.output, "w", encoding="utf-8") as f:
        f.write(hdr)

    total_bytes = sum(len(s.code) for s in stencils)
    trimmed_cnt = sum(1 for s in stencils if s.trimmed_fallthrough)
    print(f"extract_stencils [{args.arch}]: {len(stencils)} stencils, {total_bytes} bytes total, {trimmed_cnt} trailing fallthrough jmps trimmed -> {args.output}")


if __name__ == "__main__":
    main()
