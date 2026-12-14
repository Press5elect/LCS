#!/usr/bin/env python3
# PS5_GTALCS - the iOS game's arm64 code, decoded by LLVM's own AArch64 disassembler (llvm-mc
# --show-inst): every instruction as its exact LLVM opcode with typed operands, the input of the
# static recompiler (recomp64.py). Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
import os, re, struct, subprocess, sys
from dataclasses import dataclass, field

LLVM_MC = os.environ.get("LLVM_MC", "/usr/lib/llvm-20/bin/llvm-mc")
TRIPLE = "arm64-apple-ios"


@dataclass
class Insn:
    addr: int
    word: int
    op: str                 # the LLVM opcode, e.g. ADDXri
    ops: list               # ('r', name) | ('i', int) | ('f', float) | ('x', text)
    text: str               # the assembly, for comments


@dataclass
class MachO:
    data: bytes
    segments: list = field(default_factory=list)   # (name, vmaddr, vmsize, fileoff, filesize)
    sections: dict = field(default_factory=dict)   # name -> (addr, size, offset)
    function_starts: list = field(default_factory=list)

    def read(self, addr, n):
        for _, va, vs, fo, fs in self.segments:
            if va <= addr and addr + n <= va + fs:
                return self.data[fo + addr - va: fo + addr - va + n]
        return None


def load_macho(path):
    d = open(path, "rb").read()
    magic, cpu, sub, ftype, ncmds, sizeofcmds, flags, _ = struct.unpack_from("<8I", d, 0)
    assert magic == 0xFEEDFACF, "not a 64-bit Mach-O"
    m = MachO(d)
    off = 32
    fs_off = fs_size = None
    text_vm = None
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<2I", d, off)
        if cmd == 0x19:  # LC_SEGMENT_64
            name = d[off + 8: off + 24].rstrip(b"\0").decode()
            va, vs, fo, fsz, _, _, nsect, _ = struct.unpack_from("<4Q4I", d, off + 24)
            m.segments.append((name, va, vs, fo, fsz))
            if name == "__TEXT":
                text_vm = (va, fo)
            so = off + 72
            for _ in range(nsect):
                sname = d[so: so + 16].rstrip(b"\0").decode()
                saddr, ssize, soff = struct.unpack_from("<2QI", d, so + 32)
                m.sections[sname] = (saddr, ssize, soff)
                so += 80
        elif cmd == 0x26:  # LC_FUNCTION_STARTS
            fs_off, fs_size = struct.unpack_from("<2I", d, off + 8)
        off += size
    if fs_off is not None:
        addr, p, end = text_vm[0], fs_off, fs_off + fs_size
        while p < end:
            v = shift = 0
            while True:
                b = d[p]; p += 1
                v |= (b & 0x7F) << shift; shift += 7
                if b < 0x80:
                    break
            if v == 0:
                break
            addr += v
            m.function_starts.append(addr)
    return m


_reg_names = None


def reg_names():
    """LLVM's register numbers -> names, learnt by disassembling instructions that name each register."""
    global _reg_names
    if _reg_names is not None:
        return _reg_names
    words = []
    for n in range(32):
        words.append(0x8B000000 | (n << 16) | (n << 5) | n)    # add xn, xn, xn (31: xzr)
        words.append(0x0B000000 | (n << 16) | (n << 5) | n)    # add wn, wn, wn
        words.append(0x91000000 | (n << 5) | n)                # add xn|sp, xn|sp, #0
        words.append(0x11000000 | (n << 5) | n)                # add wn|wsp, ...
        words.append(0x1E202800 | (n << 16) | (n << 5) | n)    # fadd sn
        words.append(0x1E602800 | (n << 16) | (n << 5) | n)    # fadd dn
        words.append(0x4E208400 | (n << 16) | (n << 5) | n)    # add.16b vn (q regs as vN)
        words.append(0x1EE22800 | (n << 16) | (n << 5) | n)    # fadd hn
        words.append(0x3C400000 | (n << 5) | n)                # ldur bn, [xn]
        words.append(0x3CC00000 | (n << 5) | n)                # ldur qn, [xn]
        words.append(0x4C407000 | n)                            # ld1.16b {vn}, [x0]
        words.append(0x4C40A000 | n)                            # ld1.16b {vn, vn+1}
        words.append(0x4C406000 | n)                            # ld1.16b {vn..vn+2}
        words.append(0x4C402000 | n)                            # ld1.16b {vn..vn+3}
        words.append(0x0C407000 | n)                            # ld1.8b {dn}
        words.append(0x0C40A000 | n)
        words.append(0x0C406000 | n)
        words.append(0x0C402000 | n)
    names = {}
    for insn in run_mc(words, 0):
        txt = insn.text
        regs = [o[1] for o in insn.ops if o[0] == "r"]
        toks = re.findall(r"\b([xwsdqhbv]\d+|sp|wsp|xzr|wzr)\b", txt)
        if insn.op.startswith("LD1"):
            continue  # tuples: named below from the text
        for num, nm in zip(regs, toks):
            names.setdefault(num, nm)
    # tuples (D/Q pairs, triples, quads): their first register from the text
    for insn in run_mc(words, 0):
        if insn.op.startswith("LD1"):
            first = re.search(r"\{\s*v(\d+)", insn.text)
            k = insn.op  # LD1Onev16b, LD1Twov16b, ...
            num = [o[1] for o in insn.ops if o[0] == "r"][0]
            count = {"One": 1, "Two": 2, "Thr": 3, "Fou": 4}[k[3:6]]
            kind = "Q" if "16b" in k else "D"
            names.setdefault(num, f"{kind}{count}:v{first.group(1)}")
    _reg_names = names
    return names


_inst_re = re.compile(r"<MCInst #\d+ (\w+)")
_op_re = re.compile(r"<MCOperand (Reg|Imm|FPImm|Expr):([^>]*)>")


def run_mc(words, base):
    """Decodes the 32-bit words (at base, base+4, ...) with llvm-mc --show-inst."""
    src = "\n".join(" ".join("0x%02x" % b for b in struct.pack("<I", w)) for w in words) + "\n"
    out = subprocess.run([LLVM_MC, "-triple=" + TRIPLE, "-mattr=+v8.2a,+fullfp16,+lse,+rcpc", "-disassemble",
                          "-show-inst", "-output-asm-variant=1"],
                         input=src, capture_output=True, text=True).stdout
    insns, cur, i = [], None, 0
    for line in out.splitlines():
        if "<MCInst" in line:
            asm, _, rest = line.partition(";")
            cur = Insn(base + 4 * i, words[i], _inst_re.search(rest).group(1), [], asm.strip())
            insns.append(cur)
            i += 1
            line = rest
        elif cur is None or "<MCOperand" not in line:
            if line.strip() and not line.strip().startswith(";") and "invalid" in line:
                pass
            continue
        for kind, v in _op_re.findall(line):
            if kind == "Reg":
                cur.ops.append(("r", int(v)))
            elif kind == "Imm":
                cur.ops.append(("i", int(v)))
            elif kind == "FPImm":
                cur.ops.append(("f", float(v)))
            else:
                cur.ops.append(("x", v))
    return insns


def decode_range(m, start, end):
    """Every word in [start, end): undecodable words become op '?'."""
    raw = m.read(start, end - start)
    words = list(struct.unpack("<%dI" % ((end - start) // 4), raw))
    # llvm-mc skips invalid words with a warning: decode in chunks and realign by count
    out, CH = [], 20000
    for c in range(0, len(words), CH):
        chunk = words[c:c + CH]
        got = run_mc(chunk, start + 4 * c)
        if len(got) != len(chunk):
            got = []
            for j, w in enumerate(chunk):
                one = run_mc([w], start + 4 * (c + j))
                got.append(one[0] if one else Insn(start + 4 * (c + j), w, "?", [], ".word 0x%08x" % w))
        out.extend(got)
    return out


if __name__ == "__main__":
    import collections, pickle
    m = load_macho(sys.argv[1])
    a, size, _ = m.sections["__text"]
    insns = decode_range(m, a, a + size)
    c = collections.Counter(i.op for i in insns)
    print(len(insns), "instructions,", len(c), "opcodes,", len(m.function_starts), "functions")
    pickle.dump((m.function_starts, insns), open(sys.argv[2], "wb"))
    with open(sys.argv[2] + ".opcodes", "w") as f:
        for k, v in c.most_common():
            f.write(f"{v:8} {k}\n")
