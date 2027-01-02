#!/usr/bin/env python3
"""Deterministic structural/encoding tests for the pure-Lean RISC-V ELF emitter.

No QEMU or RISC-V toolchain is required.  The test:
  * compiles the Lean RISC-V encoder/decoder/ELF modules with the pinned Lean;
  * runs `RiscvElf.lean --program hello|loop --output ...` with an empty PATH
    to prove no external assembler/linker/compiler is required;
  * independently parses the emitted little-endian RISC-V ELF64 headers,
    program headers, section headers, `.text`/`.data`/`.shstrtab`, W^X PT_LOAD
    flags, congruence, entry point, and raw RV64I instruction words;
  * checks exact expected instruction words, the hello string bytes, and the
    resolved backward branch displacement for the arithmetic/loop program;
  * validates with `readelf` and `llvm-objdump` when those inspection tools
    exist (their absence is reported, not treated as a pass by itself).

Execution of the emitted RISC-V binary is not tested here because no
qemu-riscv64 is installed in this environment; see docs/lean-verification.md.
"""
from __future__ import annotations

import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
PROOFS_LEAN = ROOT / "proofs" / "lean"
LEAN = shutil.which("lean") or str(Path.home() / ".elan/bin/lean")

PAGE = 0x1000
BASE = 0x400000


def run(cmd, **kw):
    return subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, **kw)


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def lean_env():
    env = os.environ.copy()
    env["LEAN_PATH"] = str(PROOFS_LEAN)
    return env


def prepare_lean():
    steps = [
        ("RiscvEncode.lean", "RiscvEncode.olean", False),
        ("RiscvDecode.lean", "RiscvDecode.olean", True),
        ("RiscvElf.lean", None, True),
    ]
    for src, olean, needs_path in steps:
        cmd = [LEAN]
        if olean:
            cmd += ["-o", olean]
        cmd.append(src)
        env = lean_env() if needs_path or olean else os.environ.copy()
        p = run(cmd, cwd=PROOFS_LEAN, env=env)
        check(p.returncode == 0,
              f"compiling {src} failed:\n{p.stderr}\n{p.stdout}")


def emit_elf(program: str, out_path: Path):
    env = lean_env()
    env["PATH"] = "/nonexistent"
    p = run([LEAN, "--run", "RiscvElf.lean", "--",
             "--program", program, "--output", str(out_path)],
            cwd=PROOFS_LEAN, env=env)
    check(p.returncode == 0,
          f"RiscvElf {program} emission failed with isolated PATH:\n"
          f"{p.stderr}\n{p.stdout}")
    check(out_path.exists(), f"emitter did not write {out_path}")
    return out_path.read_bytes()


def u16(data, off):
    return struct.unpack_from("<H", data, off)[0]


def u32(data, off):
    return struct.unpack_from("<I", data, off)[0]


def u64(data, off):
    return struct.unpack_from("<Q", data, off)[0]


def parse_elf(data):
    check(data[:4] == b"\x7fELF", "bad ELF magic")
    check(data[4] == 2, "not ELF64")
    check(data[5] == 1 and data[6] == 1, "not little-endian ELF64 v1")
    hdr = {
        "type": u16(data, 16),
        "machine": u16(data, 18),
        "version": u32(data, 20),
        "entry": u64(data, 24),
        "phoff": u64(data, 32),
        "shoff": u64(data, 40),
        "flags": u32(data, 48),
        "ehsize": u16(data, 52),
        "phentsize": u16(data, 54),
        "phnum": u16(data, 56),
        "shentsize": u16(data, 58),
        "shnum": u16(data, 60),
        "shstrndx": u16(data, 62),
    }
    check(hdr["type"] == 2, f"expected ET_EXEC, got {hdr['type']}")
    check(hdr["machine"] == 243, f"expected EM_RISCV (243), got {hdr['machine']}")
    check(hdr["version"] == 1, "bad e_version")
    check(hdr["flags"] == 0, f"expected e_flags 0, got {hdr['flags']}")
    check(hdr["ehsize"] == 64 and hdr["phentsize"] == 56 and
          hdr["phnum"] == 2 and hdr["shentsize"] == 64 and hdr["shnum"] == 4,
          f"unexpected ELF header sizes: {hdr}")
    check(hdr["shstrndx"] == 3, f"unexpected e_shstrndx {hdr['shstrndx']}")
    check(hdr["phoff"] == 64, f"unexpected e_phoff {hdr['phoff']}")
    check(hdr["phoff"] + hdr["phnum"] * hdr["phentsize"] <= len(data),
          "program header table extends past file")
    check(hdr["shoff"] % 8 == 0 and
          hdr["shoff"] + hdr["shnum"] * hdr["shentsize"] <= len(data),
          "section header table out of bounds or misaligned")

    phdrs = []
    for i in range(hdr["phnum"]):
        off = hdr["phoff"] + i * hdr["phentsize"]
        p = {
            "type": u32(data, off),
            "flags": u32(data, off + 4),
            "offset": u64(data, off + 8),
            "vaddr": u64(data, off + 16),
            "paddr": u64(data, off + 24),
            "filesz": u64(data, off + 32),
            "memsz": u64(data, off + 40),
            "align": u64(data, off + 48),
        }
        check(p["type"] == 1, f"phdr {i} is not PT_LOAD")
        check(p["flags"] in (5, 6), f"unexpected PT_LOAD flags {p['flags']}")
        check((p["flags"] & 1) == 0 or (p["flags"] & 2) == 0,
              "W^X violation: segment writable and executable")
        check(p["align"] == PAGE, f"unexpected PT_LOAD align {p['align']}")
        check(p["offset"] % PAGE == p["vaddr"] % PAGE,
              "PT_LOAD offset/vaddr not page-congruent")
        check(p["filesz"] <= p["memsz"], "PT_LOAD memsz < filesz")
        check(p["offset"] + p["filesz"] <= len(data),
              "PT_LOAD extends past end of file")
        phdrs.append(p)
    check([p["flags"] for p in phdrs] == [5, 6],
          f"expected RX then RW PT_LOAD, got {[p['flags'] for p in phdrs]}")
    rx, rw = phdrs
    check(rx["offset"] == 0 and rx["vaddr"] == BASE, "RX segment not at base")
    check(rw["offset"] % PAGE == 0 and rw["vaddr"] == BASE + rw["offset"],
          "RW segment offset/vaddr mismatch")
    check(rx["vaddr"] <= hdr["entry"] < rx["vaddr"] + rx["memsz"],
          "entry point outside RX segment")

    shdrs = []
    for i in range(hdr["shnum"]):
        off = hdr["shoff"] + i * hdr["shentsize"]
        shdrs.append({
            "nameoff": u32(data, off),
            "type": u32(data, off + 4),
            "flags": u64(data, off + 8),
            "addr": u64(data, off + 16),
            "offset": u64(data, off + 24),
            "size": u64(data, off + 32),
            "align": u64(data, off + 48),
        })
    shstr = shdrs[hdr["shstrndx"]]
    strtab = data[shstr["offset"]:shstr["offset"] + shstr["size"]]

    def shname(sh):
        start = sh["nameoff"]
        end = strtab.index(b"\x00", start)
        return strtab[start:end].decode("ascii")

    names = [shname(sh) for sh in shdrs]
    check(names == ["", ".text", ".data", ".shstrtab"],
          f"unexpected section names {names}")
    text, dat, shstrtab = shdrs[1], shdrs[2], shdrs[3]
    check(text["type"] == 1 and text["flags"] == 6,
          f"unexpected .text type/flags: {text}")
    check(dat["type"] == 1 and dat["flags"] == 3,
          f"unexpected .data type/flags: {dat}")
    check(shstrtab["type"] == 3 and shstrtab["flags"] == 0,
          f"unexpected .shstrtab type/flags: {shstrtab}")
    check(text["addr"] == BASE + text["offset"],
          ".text address/offset mismatch")
    check(text["size"] > 0 and text["align"] == 4, "bad .text size/align")
    check(text["offset"] + text["size"] <= len(data), ".text out of bounds")
    check(dat["addr"] == BASE + dat["offset"] and dat["size"] == 16,
          ".data address/size mismatch")
    check(dat["offset"] == rw["offset"] and dat["size"] == rw["filesz"],
          ".data does not match RW segment")
    check(hdr["entry"] == text["addr"], "entry must be start of .text")
    return hdr, phdrs, shdrs, strtab


def words_from(data, text):
    raw = data[text["offset"]:text["offset"] + text["size"]]
    check(len(raw) % 4 == 0, ".text size not multiple of 4")
    return [struct.unpack_from("<I", raw, i)[0]
            for i in range(0, len(raw), 4)]


def decode_b_imm(word):
    imm = (((word >> 31) & 1) << 12) | (((word >> 7) & 1) << 11) | \
          (((word >> 25) & 0x3f) << 5) | (((word >> 8) & 0xf) << 1)
    if imm & 0x1000:
        imm -= 0x2000
    return imm


def check_rv64_words(program: str, words, text, data):
    # Every word must be a canonical RV64I word from the emitted subset.
    allowed = {
        0x13: {0},                 # OP-IMM (addi/xori/ori/andi/shift-imm)
        0x33: {0},                 # OP (add/sub/and/or/xor/sll/srl/sra/slt/sltu)
        0x03: {0, 1, 2, 3, 4, 5, 6},  # loads
        0x23: {0, 1, 2, 3},        # stores
        0x63: {0, 1, 4, 5, 6, 7},  # branches
        0x37: None,                # LUI (funct3 bits are immediate material)
        0x17: None,                # AUIPC
        0x6F: None,                # JAL (funct3 bits are immediate material)
        0x67: {0},                 # JALR
        0x73: {0},                 # SYSTEM (ecall/ebreak)
    }
    for w in words:
        opcode = w & 0x7f
        funct3 = (w >> 12) & 0x7
        check(opcode in allowed, f"unexpected opcode {opcode:#x} in {w:#010x}")
        if allowed[opcode] is not None:
            check(funct3 in allowed[opcode],
                  f"unexpected funct3 {funct3} for opcode {opcode:#x}")
    if program == "hello":
        expected = [
            0x00100513,  # addi a0, x0, 1
            0x004005b7,  # lui a1, 0x400
            0x0b058593,  # addi a1, a1, 0xb0 (hello string at 0x4000b0)
            0x01000613,  # addi a2, x0, 16
            0x04000893,  # addi a7, x0, 64 (SYS_write)
            0x00000073,  # ecall
            0x00000513,  # addi a0, x0, 0
            0x05d00893,  # addi a7, x0, 93 (SYS_exit)
            0x00000073,  # ecall
        ]
        check(words == expected, f"hello words mismatch:\n{words}\n{expected}")
        check(text["offset"] == 0xc0, f"unexpected hello .text offset {text['offset']:#x}")
        check(text["size"] == 36, f"unexpected hello .text size {text['size']}")
        check(data[176:176 + 16] == b"hello, riscv64!\n",
              "hello string bytes missing/misplaced")
    elif program == "loop":
        expected_prefix = [
            0x00000293,  # addi t0, x0, 0
            0x00000313,  # addi t1, x0, 0
            0x00a00393,  # addi t2, x0, 10
            0x00402e37,  # lui t3, 0x402
            0x000e0e13,  # addi t3, t3, 0 (RW data at 0x402000)
            0x00128293,  # addi t0, t0, 1
            0x00530333,  # add t1, t1, t0
            0x006e3023,  # sd t1, 0(t3)
        ]
        check(words[:8] == expected_prefix,
              f"loop prefix mismatch:\n{words[:8]}\n{expected_prefix}")
        # Branch at .text offset 0x20 must jump back to offset 0x14.
        branch = words[8]
        check(branch & 0x7f == 0x63 and ((branch >> 12) & 7) == 4,
              f"expected blt branch, got {branch:#010x}")
        disp = decode_b_imm(branch)
        check(disp == -12, f"expected backward branch displacement -12, got {disp}")
        branch_off = 0x20
        check(branch_off + disp == 0x14, "resolved branch target mismatch")
        check(words[9:] == [0x000e3503, 0x05d00893, 0x00000073],
              f"loop tail mismatch: {words[9:]}")
        check(text["offset"] == 0xb0, f"unexpected loop .text offset {text['offset']:#x}")
        check(text["size"] == 48, f"unexpected loop .text size {text['size']}")
        check(data[0x2000:0x2010] == b"\x00" * 16,
              "loop RW data bytes not zero")
    else:
        raise AssertionError(f"unknown program {program}")


def inspect_tools(path: Path, program: str):
    readelf = shutil.which("readelf")
    if readelf:
        p = run([readelf, "-W", "-h", "-l", "-S", str(path)])
        check(p.returncode == 0, f"readelf failed: {p.stderr}")
        out = p.stdout
        check("Machine:" in out and "RISC-V" in out,
              "readelf did not report RISC-V machine")
        check("LOAD" in out and "R E" in out and "RW " in out,
              "readelf missing RX/RW LOAD segments")
        check(".text" in out and ".data" in out and ".shstrtab" in out,
              "readelf missing expected sections")
    else:
        print("note: readelf not installed; independent ELF decoder already ran")
    objdump = shutil.which("llvm-objdump")
    if objdump:
        p = run([objdump, "-d", str(path)])
        check(p.returncode == 0, f"llvm-objdump failed: {p.stderr}")
        out = p.stdout
        check("ecall" in out, "llvm-objdump disassembly missing ecall")
        if program == "loop":
            check("blt" in out and "sd" in out and "ld" in out,
                  "llvm-objdump disassembly missing loop memory/branch ops")
        if program == "hello":
            check("lui" in out and "addi" in out,
                  "llvm-objdump disassembly missing hello ops")
    else:
        print("note: llvm-objdump not installed; independent word check already ran")


def main():
    prepare_lean()
    with tempfile.TemporaryDirectory(prefix="lore-riscv-elf-") as td:
        tmp = Path(td)
        for program in ("hello", "loop"):
            elf = tmp / f"{program}.riscv.elf"
            data = emit_elf(program, elf)
            hdr, phdrs, shdrs, strtab = parse_elf(data)
            text = shdrs[1]
            words = words_from(data, text)
            check_rv64_words(program, words, text, data)
            inspect_tools(elf, program)
            check(strtab == b"\x00.text\x00.data\x00.shstrtab\x00",
                  f"unexpected shstrtab bytes {strtab!r}")
            check(len(data) == justify_size(shdrs, hdr),
                  f"unexpected total ELF file size {len(data)}")
    # Unsupported program name should fail closed.
    env = lean_env()
    env["PATH"] = "/nonexistent"
    p = run([LEAN, "--run", "RiscvElf.lean", "--",
             "--program", "bogus", "--output", "/tmp/never-written.elf"],
            cwd=PROOFS_LEAN, env=env)
    check(p.returncode != 0, "unknown program should be rejected")
    print("riscv elf structural/encoding tests passed (no execution: no qemu-riscv64)")


def justify_size(shdrs, hdr):
    return hdr["shoff"] + hdr["shnum"] * hdr["shentsize"]


if __name__ == "__main__":
    main()
