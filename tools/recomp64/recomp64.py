#!/usr/bin/env python3
# PS5_GTALCS - static recompiler for the iOS game's arm64 code: each function of the executable's
# __text (LC_FUNCTION_STARTS) becomes one C function over the register file of src/ios/recomp/rt.h.
# A function with any instruction the translator does not know is left out, and keeps running on
# Dynarmic. The output is derived from the game's code: it is written outside the repository and
# never published (see docs in tools/recomp64/README.md).
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
import argparse, collections, os, pickle, re, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import decode  # noqa: E402


class Unsupported(Exception):
    pass


R = None  # LLVM register number -> name


def mask(n):
    return (1 << n) - 1


def decode_bit_masks(enc, regsize):
    """The value of a logical immediate (N:immr:imms, as LLVM keeps it)."""
    n, immr, imms = (enc >> 12) & 1, (enc >> 6) & 63, enc & 63
    combined = (n << 6) | (~imms & 63)
    length = combined.bit_length() - 1
    if length < 1:
        raise Unsupported("bad logical immediate")
    esize = 1 << length
    levels = esize - 1
    s, r = imms & levels, immr & levels
    welem = mask(s + 1)
    elem = ((welem >> r) | (welem << (esize - r))) & mask(esize) if r else welem
    v = 0
    for i in range(regsize // esize):
        v |= elem << (i * esize)
    return v


def vfp_expand(imm8, bits):
    sign = (imm8 >> 7) & 1
    b6 = (imm8 >> 6) & 1
    frac = imm8 & 15
    if bits == 32:
        exp = ((1 - b6) << 7) | ((b6 * 0x1F) << 2) | ((imm8 >> 4) & 3)
        return (sign << 31) | (exp << 23) | (frac << 19)
    if bits == 64:
        exp = ((1 - b6) << 10) | ((b6 * 0xFF) << 2) | ((imm8 >> 4) & 3)
        return (sign << 63) | (exp << 52) | (frac << 48)
    raise Unsupported("fp imm size")


COND_NAMES = ["eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"]


def cond_expr(c):
    """A C expression of the local flags F for condition c."""
    base = {0: "F.z", 1: "F.c", 2: "F.n", 3: "F.vf", 4: "(F.c && !F.z)", 5: "(F.n == F.vf)",
            6: "(F.n == F.vf && !F.z)", 7: "1"}[c >> 1]
    if (c & 1) and c != 15:
        return "!" + base
    return base


# element views of rc_v by lane size and signedness
UF = {8: "b", 16: "h", 32: "s", 64: "d"}
SF = {8: "sb", 16: "sh", 32: "ss", 64: "sd"}
FF = {32: "f", 64: "fd"}
CT = {8: "uint8_t", 16: "uint16_t", 32: "uint32_t", 64: "uint64_t"}
ST = {8: "int8_t", 16: "int16_t", 32: "int32_t", 64: "int64_t"}


class Fn:
    def __init__(self, start, end, insns):
        self.start, self.end, self.insns = start, end, insns


class Emitter:
    """Translates one function."""

    def __init__(self, fn, prog):
        self.fn, self.p = fn, prog
        self.out = []
        self.xs, self.vs = set(), set()
        self.flags = False
        self.labels = set()
        self.tmp = 0

    # --- registers ---------------------------------------------------------------------------
    def name(self, o):
        if o[0] != "r":
            raise Unsupported("expected a register")
        return R[o[1]]

    def xnum(self, n):
        if n in ("sp", "wsp"):
            return 31
        if n in ("xzr", "wzr"):
            return None
        return int(n[1:])

    def is64(self, n):
        return n[0] == "x" or n == "sp"

    def rd(self, o, ext64=False):
        n = self.name(o) if isinstance(o, tuple) else o
        k = self.xnum(n)
        if k is None:
            return "0ull" if self.is64(n) or n == "xzr" else "0u"
        self.xs.add(k)
        if self.is64(n):
            return f"X{k}"
        return f"(uint32_t)X{k}"

    def srd(self, o):
        """Signed read: int64_t for X, int32_t for W."""
        n = self.name(o)
        return f"(int64_t){self.rd(o)}" if self.is64(n) else f"(int32_t){self.rd(o)}"

    def wr(self, o, e):
        n = self.name(o) if isinstance(o, tuple) else o
        k = self.xnum(n)
        if k is None:
            self.emit(f"(void)({e});")
            return
        self.xs.add(k)
        if self.is64(n):
            self.emit(f"X{k} = (uint64_t)({e});")
        else:
            self.emit(f"X{k} = (uint32_t)({e});")

    def vnum(self, o):
        n = self.name(o) if isinstance(o, tuple) else o
        m = re.match(r"^(?:[QD]\d:)?[vqdshb](\d+)$", n)
        if not m:
            raise Unsupported("not a vector register: " + n)
        k = int(m.group(1))
        self.vs.add(k)
        return k

    def vtuple(self, o):
        n = self.name(o)
        m = re.match(r"^[QD](\d):v(\d+)$", n)
        if m:
            cnt, first = int(m.group(1)), int(m.group(2))
        else:
            cnt, first = 1, self.vnum(o)
        regs = [(first + i) % 32 for i in range(cnt)]
        self.vs.update(regs)
        return regs

    def V(self, o):
        return f"V{self.vnum(o)}"

    def emit(self, s):
        self.out.append("    " + s)

    def t(self):
        self.tmp += 1
        return f"_t{self.tmp}"

    # --- helpers ----------------------------------------------------------------------------
    def shifted(self, o, enc, bits):
        typ, amt = enc >> 6, enc & 63
        v = self.rd(o)
        if amt == 0 and typ in (0, 1, 2):
            return v
        if typ == 0:
            return f"(({v}) << {amt})"
        if typ == 1:
            return f"(({v}) >> {amt})"
        if typ == 2:
            return f"(({CT[bits]})((({ST[bits]})({v})) >> {amt}))"
        return f"rc_ror{bits}({v}, {amt})"

    def extended(self, o, enc, bits):
        opt, amt = enc >> 3, enc & 7
        v = self.rd(o)
        e = {0: f"(uint64_t)(uint8_t)({v})", 1: f"(uint64_t)(uint16_t)({v})", 2: f"(uint64_t)(uint32_t)({v})",
             3: f"(uint64_t)({v})", 4: f"(uint64_t)(int64_t)(int8_t)({v})", 5: f"(uint64_t)(int64_t)(int16_t)({v})",
             6: f"(uint64_t)(int64_t)(int32_t)({v})", 7: f"(uint64_t)({v})"}[opt]
        return f"(({CT[bits]})({e} << {amt}))"

    def guest(self, vm):
        """A guest address of the executable as a C expression (vmaddr + slide)."""
        return f"(0x{vm:x}ull + RC_SLIDE)"

    def sync_out(self):
        for k in sorted(self.xs):
            self.emit(f"c->x[{k}] = X{k};")
        for k in sorted(self.vs):
            self.emit(f"c->v[{k}] = V{k};")
        if self.flags:
            self.emit("c->fl = F;")

    SYNC_OUT = "/*SYNC_OUT*/"
    SYNC_IN = "/*SYNC_IN*/"

    # --- control flow -----------------------------------------------------------------------
    def inside(self, a):
        return self.fn.start <= a < self.fn.end

    def goto_or_leave(self, target, pc):
        """Code that goes to target: a label in this function, or a tail call out of it."""
        if self.inside(target):
            self.labels.add(target)
            return [f"goto L_{target:x};"]
        return [self.SYNC_OUT, self.tail(target)]

    def tail(self, target):
        if target in self.p.ok_funcs:
            return f"__attribute__((musttail)) return f_{target:x}(c);"
        return f"rc_call_ind(c, {self.guest(target)}); return;"

    def cbranch(self, cond, target, pc):
        code = self.goto_or_leave(target, pc)
        if len(code) == 1:
            self.emit(f"if ({cond}) {code[0]}")
        else:
            self.emit(f"if ({cond}) {{")
            for s in code:
                self.emit("    " + s)
            self.emit("}")

    def call(self, target, ret):
        self.xs.add(30)
        self.emit(f"X30 = {self.guest(ret)};")
        self.emit(self.SYNC_OUT)
        got = self.p.stub_got(target)
        if target in self.p.ok_funcs:
            self.emit(f"f_{target:x}(c);")
        elif got is not None:
            # an import stub (adrp x16; ldr x16, [x16, #off]; br x16): its pointer, read now
            self.emit(f"c->x[16] = rc_ld64({self.guest(got)}); rc_call(c, c->x[16]);")
        else:
            self.emit(f"rc_call(c, {self.guest(target)});")
        self.emit(self.SYNC_IN)

    # --- memory -----------------------------------------------------------------------------
    LS_RE = re.compile(r"^(LD|ST)(R|UR|P|NP)(SW|SB|SH|B|H|W|X|S|D|Q|BB|HH|SBW|SBX|SHW|SHX|SWX)?"
                       r"(ui|i|pre|post|roX|roW)$")

    SIZES = {"X": (8, "x", False, 64), "W": (4, "x", False, 32), "BB": (1, "x", False, 32), "HH": (2, "x", False, 32),
             "SBW": (1, "x", True, 32), "SBX": (1, "x", True, 64), "SHW": (2, "x", True, 32), "SHX": (2, "x", True, 64),
             "SW": (4, "x", True, 64), "B": (1, "v", False, 8), "H": (2, "v", False, 16), "S": (4, "v", False, 32),
             "D": (8, "v", False, 64), "Q": (16, "v", False, 128)}

    def load_store(self, i):
        m = self.LS_RE.match(i.op)
        if not m:
            raise Unsupported(i.op)
        ld, form, ty, mode = m.group(1) == "LD", m.group(2), m.group(3), m.group(4)
        if ty is None:
            raise Unsupported(i.op)
        if form in ("P", "NP") and ty == "SW":
            size, kind, signed, bits = 4, "x", True, 64
        else:
            size, kind, signed, bits = self.SIZES[ty]
        ops = list(i.ops)
        pair = form in ("P", "NP")
        wb = mode in ("pre", "post")
        if wb:
            ops = ops[1:]
        nregs = 2 if pair else 1
        rts, ops = ops[:nregs], ops[nregs:]
        base = self.rd(ops[0])
        if base.startswith("(uint32_t)"):
            raise Unsupported("32-bit base")
        ta = self.t()
        if mode == "ui":
            off = ops[1][1] * size
            self.emit(f"uint64_t {ta} = {base} + {off}ll;")
        elif mode == "i":
            off = ops[1][1] * (size if pair else 1)
            self.emit(f"uint64_t {ta} = {base} + {off}ll;")
        elif mode == "pre":
            off = ops[1][1] * (size if pair else 1)
            self.emit(f"uint64_t {ta} = {base} + {off}ll;")
        elif mode == "post":
            off = ops[1][1] * (size if pair else 1)
            self.emit(f"uint64_t {ta} = {base};")
        else:  # roX / roW
            idx = self.name(ops[1])
            sext, doshift = ops[2][1], ops[3][1]
            sh = {1: 0, 2: 1, 4: 2, 8: 3, 16: 4}[size] if doshift else 0
            iv = self.rd(ops[1])
            if mode == "roW":
                iv = f"(uint64_t)(int64_t)(int32_t){iv}" if sext else f"(uint64_t)(uint32_t){iv}"
            elif sext:
                iv = f"(uint64_t){iv}"  # sxtx
            self.emit(f"uint64_t {ta} = {base} + ({iv} << {sh});")
        # values to store are read before any writeback
        for k, rt in enumerate(rts):
            a = ta if k == 0 else f"{ta} + {size}"
            if kind == "x":
                if ld:
                    v = f"rc_ld{size * 8}({a})"
                    if signed:
                        v = f"(int64_t)({ST[size * 8]}){v}" if bits == 64 else f"(uint32_t)(int32_t)({ST[size * 8]}){v}"
                    self.wr(rt, v)
                else:
                    self.emit(f"rc_st{size * 8}({a}, ({CT[size * 8]}){self.rd(rt)});")
            else:
                vv = self.V(rt)
                if ld:
                    self.emit(f"{vv}.d[0] = 0; {vv}.d[1] = 0; rc_ldv(&{vv}, {a}, {size});")
                else:
                    self.emit(f"rc_stv(&{vv}, {a}, {size});")
        if pair and ld and kind == "x":
            pass
        if wb:
            nb = f"{ta} + {off}ll" if mode == "post" else ta
            # writeback register is the base (sp or x)
            bn = self.name(ops[0])
            self.wr(bn, nb)

    # --- one instruction --------------------------------------------------------------------
    def insn(self, i, idx):
        op, o = i.op, i.ops
        pc = i.addr
        nxt = pc + 4

        # branches
        if op == "B":
            for s in self.goto_or_leave(pc + 4 * o[0][1], pc):
                self.emit(s)
            return
        if op == "Bcc":
            self.flags = True
            c = o[0][1]
            self.cbranch(cond_expr(c), pc + 4 * o[1][1], pc)
            return
        if op in ("CBZX", "CBZW", "CBNZX", "CBNZW"):
            v = self.rd(o[0])
            cond = f"{v} == 0" if op.startswith("CBZ") else f"{v} != 0"
            self.cbranch(cond, pc + 4 * o[1][1], pc)
            return
        if op in ("TBZX", "TBZW", "TBNZX", "TBNZW"):
            v = self.rd(o[0])
            bit = o[1][1]
            cond = f"!(({v} >> {bit}) & 1)" if op.startswith("TBZ") else f"(({v} >> {bit}) & 1)"
            self.cbranch(cond, pc + 4 * o[2][1], pc)
            return
        if op == "BL":
            self.call(pc + 4 * o[0][1], nxt)
            return
        if op == "BLR":
            tv = self.t()
            self.emit(f"uint64_t {tv} = {self.rd(o[0])};")
            self.xs.add(30)
            self.emit(f"X30 = {self.guest(nxt)};")
            self.emit(self.SYNC_OUT)
            self.emit(f"rc_call_ind(c, {tv});")
            self.emit(self.SYNC_IN)
            return
        if op == "RET":
            v = self.rd(o[0])
            self.emit(f"if ({v} != ret0) rc_bad_return(c, {self.guest(self.fn.start)}, {v}, ret0);")
            self.emit(self.SYNC_OUT)
            self.emit("return;")
            return
        if op == "BR":
            self.br(i, idx)
            return
        if op == "BRK":
            self.emit(self.SYNC_OUT)
            self.emit(f"rc_brk(c, {self.guest(pc)}, {o[0][1]});")
            self.emit("return;")
            return
        if op in ("HINT", "DMB", "DSB", "ISB"):
            if op != "HINT":
                self.emit("__atomic_thread_fence(__ATOMIC_SEQ_CST);")
            return
        if op == "CLREX":
            self.emit("c->excl_addr = ~0ull;")
            return

        m = self.LS_RE.match(op)
        if m and m.group(3) is not None:
            self.load_store(i)
            return

        f = getattr(self, "op_" + op, None)
        if f:
            f(o, i)
            return
        if self.integer(op, o, i):
            return
        if self.fp(op, o, i):
            return
        if self.neon(op, o, i):
            return
        raise Unsupported(op)

    # --- BR and jump tables -----------------------------------------------------------------
    def br(self, i, idx):
        ins = self.fn.insns
        tgt = self.name(i.ops[0])
        targets = self.jump_table(idx, tgt)
        v = self.rd(i.ops[0])
        if targets is None and self.table_shaped(idx, tgt):
            # a jump table whose entries were not found: the jump would land inside this function,
            # which the recompiled code cannot do (it stopped there, vm 0x100245b5c): Dynarmic runs it
            raise Unsupported("BR (jump table not resolved)")
        if targets is None:
            self.emit(self.SYNC_OUT)
            self.emit(f"rc_tail(c, {v}, {self.guest(self.fn.start)}, {self.guest(self.fn.end)});")
            self.emit("return;")
            return
        self.emit(f"switch ({v} - RC_SLIDE) {{")
        for a in sorted(set(targets)):
            self.labels.add(a)
            self.emit(f"case 0x{a:x}ull: goto L_{a:x};")
        self.emit("default: break;")
        self.emit("}")
        self.emit(self.SYNC_OUT)
        self.emit(f"rc_tail(c, {v}, {self.guest(self.fn.start)}, {self.guest(self.fn.end)});")
        self.emit("return;")

    def table_shaped(self, idx, tgt):
        # the target computed as base + entry << n, close before the BR
        for x in reversed(self.fn.insns[max(0, idx - 16):idx]):
            if x.ops and x.ops[0][0] == "r" and R.get(x.ops[0][1]) == tgt:
                return x.op in ("ADDXrs", "ADDXrx", "ADDXrx64")
        return False

    def jump_table(self, idx, tgt):
        ins = self.fn.insns
        lo = max(0, idx - 16)
        win = ins[lo:idx]
        def find(pred):
            for k in range(len(win) - 1, -1, -1):
                if pred(win[k]):
                    return k, win[k]
            return None, None
        # add tgt, base, ent, lsl #2
        k, add = find(lambda x: x.op == "ADDXrs" and R[x.ops[0][1]] == tgt)
        if add is None or add.ops[3][1] != 2:
            return None
        breg, ereg = R[add.ops[1][1]], R[add.ops[2][1]]
        k2, ld = find(lambda x: x.op in ("LDRBBroX", "LDRHHroX", "LDRSWroX", "LDRWroX") and R[x.ops[0][1]][1:] == ereg[1:])
        if ld is None:
            return None
        treg, ireg = R[ld.ops[1][1]], R[ld.ops[2][1]]
        esz = {"LDRBBroX": 1, "LDRHHroX": 2, "LDRSWroX": 4, "LDRWroX": 4}[ld.op]
        _, adr = find(lambda x: x.op == "ADR" and R[x.ops[0][1]] == breg)
        if adr is None:
            return None
        base = adr.addr + adr.ops[1][1]
        # the table's address may be set up before a loop: the last writes of treg in the function
        # before the load (treg may be reused between the load and the BR: vm 0x100245b54 copies
        # into it). The switch compares the computed target itself, so a wrong guess can only
        # leave a target out, never send one to the wrong place.
        addt = adrp = None
        for x in reversed(ins[:lo + k2]):
            if not x.ops or x.ops[0][0] != "r" or R.get(x.ops[0][1]) != treg:
                continue
            if addt is None:
                if x.op != "ADDXri":
                    return None
                addt = x
            elif x.op == "ADRP":
                adrp = x
                break
            else:
                return None
        if addt is None or adrp is None:
            return None
        table = ((adrp.addr & ~0xFFF) + (adrp.ops[1][1] << 12)) + (addt.ops[2][1] << addt.ops[3][1])
        kc, cmp = find(lambda x: x.op in ("SUBSWri", "SUBSXri") and R[x.ops[0][1]] in ("wzr", "xzr")
                       and R[x.ops[1][1]][1:] == ireg[1:])
        if cmp is not None:
            # the compare bounds the index only if the index is not written after it
            for x in win[kc + 1:k2]:
                if x.ops and x.ops[0][0] == "r" and R.get(x.ops[0][1], "")[1:] == ireg[1:]:
                    cmp = None
                    break
        # the bound: a compare of the index in the window when there is one; otherwise entries up to
        # the first that leaves the function (extra labels cost nothing: the switch is on the target)
        bounded = cmp is not None
        n = (cmp.ops[2][1] << cmp.ops[3][1]) + 1 if bounded else 256
        if n > 4096:
            return None
        raw = self.p.macho.read(table, n * esz)
        while raw is None and n > 1:
            n //= 2
            raw = self.p.macho.read(table, n * esz)
        if raw is None:
            return None
        out = []
        for j in range(n):
            if esz == 1:
                e = raw[j]
            elif esz == 2:
                e = struct.unpack_from("<H", raw, 2 * j)[0]
            elif ld.op == "LDRSWroX":
                e = struct.unpack_from("<i", raw, 4 * j)[0]
            else:
                e = struct.unpack_from("<I", raw, 4 * j)[0]
            a = base + 4 * e
            if not self.inside(a):
                if bounded:
                    return None
                break
            out.append(a)
        if not out:
            return None
        return out

    # --- integer ----------------------------------------------------------------------------
    def integer(self, op, o, i):
        m = re.match(r"^(ADD|SUB)(S?)([WX])(ri|rs|rx|rx64)$", op)
        if m:
            sub, setf, bits = m.group(1) == "SUB", m.group(2) == "S", 64 if m.group(3) == "X" else 32
            a = self.rd(o[1])
            if m.group(4) == "ri":
                b = f"({o[2][1] << o[3][1]}ull)" if bits == 64 else f"({o[2][1] << o[3][1]}u)"
            elif m.group(4) == "rs":
                b = self.shifted(o[2], o[3][1], bits)
            else:
                b = self.extended(o[2], o[3][1], bits)
            if setf:
                self.flags = True
                r = self.t()
                T = CT[bits]
                self.emit(f"{T} {r};")
                if sub:
                    self.emit(f"RC_ADDS{bits}({r}, {a}, ~({T})({b}), 1, &F);")
                else:
                    self.emit(f"RC_ADDS{bits}({r}, {a}, {b}, 0, &F);")
                self.wr(o[0], r)
            else:
                self.wr(o[0], f"{a} {'-' if sub else '+'} {b}")
            return True
        m = re.match(r"^(AND|ORR|EOR|ANDS|BIC|BICS|ORN|EON)([WX])(ri|rs)$", op)
        if m:
            kind, bits = m.group(1), 64 if m.group(2) == "X" else 32
            a = self.rd(o[1])
            if m.group(3) == "ri":
                b = f"0x{decode_bit_masks(o[2][1], bits):x}ull"
            else:
                b = self.shifted(o[2], o[3][1], bits)
            T = CT[bits]
            if kind in ("BIC", "BICS", "ORN", "EON"):
                b = f"(({T})~({b}))"
            e = {"AND": "&", "ANDS": "&", "BIC": "&", "BICS": "&", "ORR": "|", "ORN": "|", "EOR": "^", "EON": "^"}[kind]
            r = self.t()
            self.emit(f"{T} {r} = ({T})({a} {e} {b});")
            if kind in ("ANDS", "BICS"):
                self.flags = True
                self.emit(f"F.n = (uint8_t)({r} >> {bits - 1}); F.z = {r} == 0; F.c = 0; F.vf = 0;")
            self.wr(o[0], r)
            return True
        m = re.match(r"^MOV([ZNK])([WX])i$", op)
        if m:
            bits = 64 if m.group(2) == "X" else 32
            if m.group(1) == "K":
                imm, sh = o[2][1], o[3][1]
                self.wr(o[0], f"({self.rd(o[1])} & ~0x{0xFFFF << sh:x}ull) | 0x{imm << sh:x}ull")
            else:
                imm, sh = o[1][1], o[2][1]
                v = imm << sh
                if m.group(1) == "N":
                    v = ~v & mask(bits)
                self.wr(o[0], f"0x{v:x}ull")
            return True
        m = re.match(r"^([US]BFM|BFM)([WX])ri$", op)
        if m:
            bits = 64 if m.group(2) == "X" else 32
            T, S = CT[bits], ST[bits]
            if m.group(1) == "BFM":
                d, n, immr, imms = o[0], o[2], o[3][1], o[4][1]
            else:
                d, n, immr, imms = o[0], o[1], o[2][1], o[3][1]
            nv = f"(({T}){self.rd(n)})"
            if m.group(1) == "UBFM":
                if imms >= immr:
                    w = imms - immr + 1
                    e = f"(({nv} >> {immr}) & 0x{mask(w):x}ull)"
                else:
                    e = f"(({T})(({nv} & 0x{mask(imms + 1):x}ull) << {bits - immr}))"
            elif m.group(1) == "SBFM":
                if imms >= immr:
                    w = imms - immr + 1
                    e = f"(({T})((({S})({T})({nv} << {bits - 1 - imms})) >> {bits - w}))"
                else:
                    w = imms + 1
                    e = f"(({T})((({S})({T})({nv} << {bits - w})) >> {bits - w}) << {bits - immr})"
            else:
                dv = f"(({T}){self.rd(o[1])})"
                if imms >= immr:
                    w = imms - immr + 1
                    e = f"(({dv} & ~0x{mask(w):x}ull) | (({nv} >> {immr}) & 0x{mask(w):x}ull))"
                else:
                    w = imms + 1
                    dm = (mask(w) << (bits - immr)) & mask(bits)
                    e = f"(({dv} & ~0x{dm:x}ull) | (({T})(({nv} & 0x{mask(w):x}ull) << {bits - immr})))"
            self.wr(d, e)
            return True
        m = re.match(r"^CS(EL|INC|INV|NEG)([WX])r$", op)
        if m:
            self.flags = True
            bits = 64 if m.group(2) == "X" else 32
            T = CT[bits]
            b = self.rd(o[2])
            b = {"EL": b, "INC": f"({T})({b} + 1)", "INV": f"({T})~{b}", "NEG": f"({T})(0 - {b})"}[m.group(1)]
            self.wr(o[0], f"{cond_expr(o[3][1])} ? ({T}){self.rd(o[1])} : ({T}){b}")
            return True
        m = re.match(r"^CC(MP|MN)([WX])(i|r)$", op)
        if m:
            self.flags = True
            bits = 64 if m.group(2) == "X" else 32
            T = CT[bits]
            a = self.rd(o[0])
            b = f"({o[1][1]}u)" if m.group(3) == "i" else self.rd(o[1])
            nzcv, c = o[2][1], o[3][1]
            r = self.t()
            self.emit(f"if ({cond_expr(c)}) {{ {T} {r};")
            if m.group(1) == "MP":
                self.emit(f"    RC_ADDS{bits}({r}, {a}, ~({T})({b}), 1, &F); (void){r};")
            else:
                self.emit(f"    RC_ADDS{bits}({r}, {a}, ({T})({b}), 0, &F); (void){r};")
            self.emit(f"}} else rc_nzcv(&F, {nzcv});")
            return True
        m = re.match(r"^(LSL|LSR|ASR|ROR)V([WX])r$", op)
        if m:
            bits = 64 if m.group(2) == "X" else 32
            T, S = CT[bits], ST[bits]
            a, s = self.rd(o[1]), f"({self.rd(o[2])} & {bits - 1})"
            e = {"LSL": f"({T})({a} << {s})", "LSR": f"({T})({a} >> {s})", "ASR": f"({T})(({S}){a} >> {s})",
                 "ROR": f"rc_ror{bits}({a}, {s})"}[m.group(1)]
            self.wr(o[0], e)
            return True
        m = re.match(r"^(MADD|MSUB)([WX])rrr$", op)
        if m:
            bits = 64 if m.group(2) == "X" else 32
            T = CT[bits]
            p = f"({T})({self.rd(o[1])} * {self.rd(o[2])})"
            self.wr(o[0], f"{self.rd(o[3])} {'+' if m.group(1) == 'MADD' else '-'} {p}")
            return True
        m = re.match(r"^([SU])M(ADD|SUB)Lrrr$", op)
        if m:
            cast = "(int64_t)(int32_t)" if m.group(1) == "S" else "(uint64_t)(uint32_t)"
            p = f"(uint64_t)({cast}{self.rd(o[1])} * {cast}{self.rd(o[2])})"
            self.wr(o[0], f"{self.rd(o[3])} {'+' if m.group(2) == 'ADD' else '-'} {p}")
            return True
        if op == "UMULHrr":
            self.wr(o[0], f"(uint64_t)(((unsigned __int128){self.rd(o[1])} * {self.rd(o[2])}) >> 64)")
            return True
        if op == "SMULHrr":
            self.wr(o[0], f"(uint64_t)(((__int128)(int64_t){self.rd(o[1])} * (int64_t){self.rd(o[2])}) >> 64)")
            return True
        m = re.match(r"^([US])DIV([WX])r$", op)
        if m:
            bits = 64 if m.group(2) == "X" else 32
            fn = f"rc_{m.group(1).lower()}div{bits}"
            if m.group(1) == "S":
                self.wr(o[0], f"{fn}(({ST[bits]}){self.rd(o[1])}, ({ST[bits]}){self.rd(o[2])})")
            else:
                self.wr(o[0], f"{fn}({self.rd(o[1])}, {self.rd(o[2])})")
            return True
        if op in ("CLZXr", "CLZWr"):
            self.wr(o[0], f"rc_clz{64 if op[3] == 'X' else 32}({self.rd(o[1])})")
            return True
        if op == "REVWr":
            self.wr(o[0], f"__builtin_bswap32({self.rd(o[1])})")
            return True
        if op == "REVXr":
            self.wr(o[0], f"__builtin_bswap64({self.rd(o[1])})")
            return True
        if op == "REV16Wr":
            v = self.rd(o[1])
            self.wr(o[0], f"(uint32_t)((({v} & 0x00FF00FFu) << 8) | (({v} >> 8) & 0x00FF00FFu))")
            return True
        if op in ("EXTRWrri", "EXTRXrri"):
            bits = 64 if op[4] == "X" else 32
            n, mm, lsb = self.rd(o[1]), self.rd(o[2]), o[3][1]
            if lsb == 0:
                self.wr(o[0], mm)
            else:
                T = CT[bits]
                self.wr(o[0], f"({T})(({T}){mm} >> {lsb}) | ({T})(({T}){n} << {bits - lsb})")
            return True
        if op == "ADRP":
            self.wr(o[0], self.guest((i.addr & ~0xFFF) + (o[1][1] << 12)))
            return True
        if op == "ADR":
            self.wr(o[0], self.guest(i.addr + o[1][1]))
            return True
        # atomics
        if op in ("LDAXRX", "LDXRX"):
            self.wr(o[0], f"rc_ldx64(c, {self.rd(o[1])})")
            return True
        if op in ("LDAXRW", "LDXRW"):
            self.wr(o[0], f"rc_ldx32(c, {self.rd(o[1])})")
            return True
        if op in ("STLXRX", "STXRX"):
            self.wr(o[0], f"rc_stx64(c, {self.rd(o[2])}, {self.rd(o[1])})")
            return True
        if op in ("STLXRW", "STXRW"):
            self.wr(o[0], f"rc_stx32(c, {self.rd(o[2])}, {self.rd(o[1])})")
            return True
        if op in ("LDXPX", "LDAXPX"):
            a, b = self.t(), self.t()
            self.emit(f"uint64_t {a}, {b}; rc_ldxp64(c, {self.rd(o[2])}, &{a}, &{b});")
            self.wr(o[0], a)
            self.wr(o[1], b)
            return True
        if op in ("STXPX", "STLXPX"):
            self.wr(o[0], f"rc_stxp64(c, {self.rd(o[3])}, {self.rd(o[1])}, {self.rd(o[2])})")
            return True
        m = re.match(r"^LDAR([BHWX])$", op)
        if m:
            sz = {"B": 8, "H": 16, "W": 32, "X": 64}[m.group(1)]
            self.wr(o[0], f"__atomic_load_n(({CT[sz]}*)RC_M({self.rd(o[1])}), __ATOMIC_SEQ_CST)")
            return True
        m = re.match(r"^STLR([BHWX])$", op)
        if m:
            sz = {"B": 8, "H": 16, "W": 32, "X": 64}[m.group(1)]
            self.emit(f"__atomic_store_n(({CT[sz]}*)RC_M({self.rd(o[1])}), ({CT[sz]}){self.rd(o[0])}, __ATOMIC_SEQ_CST);")
            return True
        return False

    # --- scalar floating point --------------------------------------------------------------
    def fs(self, o):  # read a scalar float/double by register name
        n = self.name(o)
        k = self.vnum(o)
        return {"s": f"V{k}.f[0]", "d": f"V{k}.fd[0]"}[n[0]], n[0]

    def fw(self, o, e):
        n = self.name(o)
        k = self.vnum(o)
        field = {"s": "f", "d": "fd", "h": "h", "b": "b"}[n[0]]
        self.emit(f"RC_WV(V{k}, {field}, {e});")

    def fp(self, op, o, i):
        m = re.match(r"^F(ADD|SUB|MUL|DIV|MIN|MAX|MINNM|MAXNM|NMUL)([SD])rr$", op)
        if m:
            a, t = self.fs(o[1])
            b, _ = self.fs(o[2])
            p = "f" if t == "s" else "d"
            k = m.group(1)
            fn = {"ADD": f"rc_{p}add", "SUB": f"rc_{p}sub", "MUL": f"rc_{p}mul", "DIV": f"rc_{p}div",
                  "MIN": f"rc_{p}min", "MAX": f"rc_{p}max", "MINNM": f"rc_{p}minnm", "MAXNM": f"rc_{p}maxnm",
                  "NMUL": f"rc_{p}mul"}[k]
            if p == "d" and k == "MAXNM":
                fn = "rc_dmaxnm"
            e = f"{fn}({a}, {b})"
            if k == "NMUL":
                e = f"rc_fneg{t}({e})"
            self.fw(o[0], e)
            return True
        if op == "FABD32" or op == "FABD64":
            a, t = self.fs(o[1])
            b, _ = self.fs(o[2])
            self.fw(o[0], f"rc_{'f' if t == 's' else 'd'}abd({a}, {b})")
            return True
        m = re.match(r"^F(N?)M(ADD|SUB)([SD])rrr$", op)
        if m:
            n, t = self.fs(o[1])
            mm, _ = self.fs(o[2])
            a, _ = self.fs(o[3])
            p = "f" if t == "s" else "d"
            neg = f"rc_fneg{t}"
            if m.group(2) == "SUB":
                n = f"{neg}({n})"
            if m.group(1) == "N":
                a = f"{neg}({a})"
                if m.group(2) == "ADD":
                    n = f"{neg}({n})"
                else:
                    n = n[len(neg) + 1:-1]
            self.fw(o[0], f"rc_{p}fma({n}, {mm}, {a})")
            return True
        m = re.match(r"^F(NEG|ABS|SQRT|MOV|RINTM|RINTP)([SD])r$", op)
        if m:
            a, t = self.fs(o[1])
            p = "f" if t == "s" else "d"
            k = m.group(1)
            e = {"NEG": f"rc_fneg{t}({a})", "ABS": f"rc_fabs{t}({a})", "SQRT": f"rc_{p}sqrt({a})", "MOV": a,
                 "RINTM": f"rc_frintm{'f' if t == 's' else 'd'}({a})", "RINTP": f"rc_frintp{'' if t == 's' else 'd'}({a})"}[k]
            self.fw(o[0], e)
            return True
        m = re.match(r"^FMOV([SD])i$", op)
        if m:
            if m.group(1) == "S":
                self.fw(o[0], f"rc_bitsf(0x{vfp_expand(o[1][1], 32):x}u)")
            else:
                self.fw(o[0], f"rc_bitsd(0x{vfp_expand(o[1][1], 64):x}ull)")
            return True
        if op == "FMOVWSr":
            self.fw(o[0], f"rc_bitsf({self.rd(o[1])})")
            return True
        if op == "FMOVXDr":
            self.fw(o[0], f"rc_bitsd({self.rd(o[1])})")
            return True
        if op == "FMOVSWr":
            self.wr(o[0], f"V{self.vnum(o[1])}.s[0]")
            return True
        if op == "FMOVDXr":
            self.wr(o[0], f"V{self.vnum(o[1])}.d[0]")
            return True
        if op == "FCVTSDr":  # fcvt s, d
            a, _ = self.fs(o[1])
            self.fw(o[0], f"rc_d2f({a})")
            return True
        if op == "FCVTDSr":
            a, _ = self.fs(o[1])
            self.fw(o[0], f"rc_f2d({a})")
            return True
        m = re.match(r"^FC(MPE?|CMPE?)([SD])r(r|i)$", op)
        if m:
            self.flags = True
            a, t = self.fs(o[0])
            if m.group(3) == "i":
                b = "0.0"
            else:
                b, _ = self.fs(o[1])
            if m.group(1).startswith("C"):
                nzcv, c = o[2][1], o[3][1]
                self.emit(f"rc_nzcv(&F, {cond_expr(c)} ? rc_fcmp({a}, {b}) : {nzcv});")
            else:
                self.emit(f"rc_nzcv(&F, rc_fcmp({a}, {b}));")
            return True
        m = re.match(r"^FCSEL([SD])rrr$", op)
        if m:
            self.flags = True
            a, _ = self.fs(o[1])
            b, _ = self.fs(o[2])
            self.fw(o[0], f"{cond_expr(o[3][1])} ? {a} : {b}")
            return True
        # int <-> float
        m = re.match(r"^([SU])CVTF(U[WX])([SD])ri$", op)
        if m:
            s, src, dst = m.group(1), m.group(2), m.group(3)
            v = self.rd(o[1])
            it = ("int64_t" if src == "UX" else "int32_t") if s == "S" else ("uint64_t" if src == "UX" else "uint32_t")
            ft = "float" if dst == "S" else "double"
            e = f"({ft})({it}){v}"
            if len(o) > 2 and o[2][1]:
                e = f"(({ft})({it}){v} / {float(2 ** o[2][1])!r})"
            self.fw(o[0], e)
            return True
        m = re.match(r"^FCVT([ZMP])([SU])(U[WX])([SD])(r|ri)$", op)
        if m:
            rnd, s, dst, src = m.group(1), m.group(2), m.group(3), m.group(4)
            a, _ = self.fs(o[1])
            a = f"(double){a}"
            if m.group(5) == "ri":
                a = f"({a} * {float(2 ** o[2][1])!r})"
            if dst == "UX":
                if rnd != "Z":
                    raise Unsupported(op)
                self.wr(o[0], f"rc_cvt_{s.lower()}64({a})")
            else:
                sfx = {"Z": "", "M": "m", "P": "p"}[rnd]
                self.wr(o[0], f"rc_cvt_{s.lower()}32{sfx}({a})")
            return True
        m = re.match(r"^FCVTZ([SU])S([WX])([SD])ri$", op)  # to fixed point
        if m:
            a, _ = self.fs(o[1])
            a = f"((double){a} * {float(2 ** o[2][1])!r})"
            self.wr(o[0], f"rc_cvt_{m.group(1).lower()}{64 if m.group(2) == 'X' else 32}({a})")
            return True
        m = re.match(r"^([SU])CVTFS([WX])([SD])ri$", op)  # from fixed point
        if m:
            s, src, dst = m.group(1), m.group(2), m.group(3)
            it = ("int64_t" if src == "X" else "int32_t") if s == "S" else ("uint64_t" if src == "X" else "uint32_t")
            ft = "float" if dst == "S" else "double"
            # exact: the integer to double is exact for 32-bit sources; 64-bit sources would round twice
            if src == "X":
                raise Unsupported(op)
            self.fw(o[0], f"({ft})((double)({it}){self.rd(o[1])} / {float(2 ** o[2][1])!r})")
            return True
        return False

    # --- NEON -------------------------------------------------------------------------------
    ARR_RE = re.compile(r"^([A-Z0-9]+?)v(\d+)([if])(\d+)(.*)$")

    def neon(self, op, o, i):
        f = getattr(self, "nv_" + op, None)
        if f:
            f(o, i)
            return True
        m = self.ARR_RE.match(op)
        if not m:
            return False
        base, lanes, kind, esz, rest = m.group(1), int(m.group(2)), m.group(3), int(m.group(4)), m.group(5)
        total = lanes * esz
        if total not in (64, 128) and rest not in ("_shift",):
            if not (lanes == 1 and base in ("SCVTF", "UCVTF", "FMUL", "FMLA", "FMLS", "CMEQ", "CMHI")):
                pass
        isf = base.startswith("F") or base in ("SCVTF", "UCVTF")
        fld = FF.get(esz) if isf else UF[esz]
        sfl = SF[esz]
        T, S = CT[esz], ST[esz]
        d = self.vnum(o[0])

        def lanes_op(nl, expr_fn, srcs_wide=True, out_field=None, zero_hi=None):
            out_field = out_field or fld
            r = self.t()
            self.emit(f"{{ rc_v {r}; {r}.d[0] = 0; {r}.d[1] = 0;")
            for L in range(nl):
                self.emit(f"    {r}.{out_field}[{L}] = {expr_fn(L)};")
            self.emit(f"    V{d} = {r}; }}")

        BIN_F = {"FADD": "rc_{p}add({a}, {b})", "FSUB": "rc_{p}sub({a}, {b})", "FMUL": "rc_{p}mul({a}, {b})",
                 "FDIV": "rc_{p}div({a}, {b})", "FMIN": "rc_{p}min({a}, {b})", "FMAX": "rc_{p}max({a}, {b})",
                 "FMINNM": "rc_{p}minnm({a}, {b})", "FMAXNM": "rc_{p}maxnm({a}, {b})", "FABD": "rc_{p}abd({a}, {b})"}
        FCMP = {"FCMEQ": "==", "FCMGT": ">", "FCMGE": ">="}
        # (products in uint64_t: 8- and 16-bit lanes would multiply as int and could overflow it)
        BIN_I = {"ADD": "({T})({a} + {b})", "SUB": "({T})({a} - {b})", "MUL": "({T})((uint64_t){a} * {b})",
                 "CMEQ": "({a} == {b} ? ({T})~0ull : 0)", "CMHI": "({a} > {b} ? ({T})~0ull : 0)",
                 "CMHS": "({a} >= {b} ? ({T})~0ull : 0)", "CMTST": "(({a} & {b}) ? ({T})~0ull : 0)",
                 "UMIN": "({a} < {b} ? {a} : {b})", "UMAX": "({a} > {b} ? {a} : {b})",
                 "UHADD": "({T})(((uint64_t){a} + {b}) >> 1)", "UQSUB": "({a} > {b} ? ({T})({a} - {b}) : 0)",
                 "USHL": "({T})rc_ushl({a}, (int64_t)({S}){b}, {esz})"}
        BIN_S = {"CMGT": "({a} > {b} ? ({T})~0ull : 0)", "CMGE": "({a} >= {b} ? ({T})~0ull : 0)",
                 "SMIN": "({T})({a} < {b} ? {a} : {b})", "SMAX": "({T})({a} > {b} ? {a} : {b})",
                 "SHADD": "({T})(((int64_t){a} + {b}) >> 1)", "SSHL": "({T})rc_sshl({a}, {b}, {esz})"}
        BITW = {"AND": "{a} & {b}", "ORR": "{a} | {b}", "EOR": "{a} ^ {b}", "BIC": "{a} & ~{b}", "ORN": "{a} | ~{b}"}
        p = "f" if esz == 32 else "d"
        nl = lanes

        if rest == "" and len(o) == 3 and base in BIN_F and total in (64, 128):
            a, b = self.vnum(o[1]), self.vnum(o[2])
            lanes_op(nl, lambda L: BIN_F[base].format(p=p, a=f"V{a}.{fld}[{L}]", b=f"V{b}.{fld}[{L}]"))
            return True
        if rest == "" and len(o) == 3 and base in FCMP:
            a, b = self.vnum(o[1]), self.vnum(o[2])
            mac = "RC_FCM" if esz == 32 else "RC_DCM"
            fl = FF[esz]
            lanes_op(nl, lambda L: f"{mac}(V{a}.{fl}[{L}], {FCMP[base]}, V{b}.{fl}[{L}])", out_field=UF[esz])
            return True
        if rest == "rz" and base in ("FCMEQ", "FCMGT", "FCMGE", "FCMLT", "FCMLE"):
            a = self.vnum(o[1])
            opx = {"FCMEQ": "==", "FCMGT": ">", "FCMGE": ">=", "FCMLT": "<", "FCMLE": "<="}[base]
            mac = "RC_FCM" if esz == 32 else "RC_DCM"
            fl = FF[esz]
            lanes_op(nl, lambda L: f"{mac}(V{a}.{fl}[{L}], {opx}, 0.0)", out_field=UF[esz])
            return True
        if rest == "rz" and base in ("CMEQ", "CMGT", "CMGE", "CMLT", "CMLE"):
            a = self.vnum(o[1])
            opx = {"CMEQ": "==", "CMGT": ">", "CMGE": ">=", "CMLT": "<", "CMLE": "<="}[base]
            lanes_op(nl, lambda L: f"(V{a}.{sfl}[{L}] {opx} 0 ? ({T})~0ull : 0)", out_field=UF[esz])
            return True
        if rest == "" and len(o) == 3 and base in BIN_I and not isf:
            a, b = self.vnum(o[1]), self.vnum(o[2])
            lanes_op(nl, lambda L: BIN_I[base].format(T=T, S=S, esz=esz, a=f"V{a}.{UF[esz]}[{L}]", b=f"V{b}.{UF[esz]}[{L}]"))
            return True
        if rest == "" and len(o) == 3 and base in BIN_S:
            a, b = self.vnum(o[1]), self.vnum(o[2])
            lanes_op(nl, lambda L: BIN_S[base].format(T=T, esz=esz, a=f"V{a}.{sfl}[{L}]", b=f"V{b}.{sfl}[{L}]"),
                     out_field=UF[esz])
            return True
        if rest == "" and len(o) == 3 and base in BITW and esz == 8:
            a, b = self.vnum(o[1]), self.vnum(o[2])
            lanes_op(total // 64, lambda L: BITW[base].format(a=f"V{a}.d[{L}]", b=f"V{b}.d[{L}]"), out_field="d")
            return True
        if rest == "" and len(o) == 4 and base in ("BIT", "BIF", "BSL") and esz == 8:
            dd, n, mm = self.vnum(o[1]), self.vnum(o[2]), self.vnum(o[3])
            def e(L):
                D, N, M = f"V{dd}.d[{L}]", f"V{n}.d[{L}]", f"V{mm}.d[{L}]"
                return {"BIT": f"({D} & ~{M}) | ({N} & {M})", "BIF": f"({D} & {M}) | ({N} & ~{M})",
                        "BSL": f"({D} & {N}) | (~{D} & {M})"}[base]
            lanes_op(total // 64, e, out_field="d")
            return True
        if rest == "" and len(o) == 2 and base == "NOT" and esz == 8:
            a = self.vnum(o[1])
            lanes_op(total // 64, lambda L: f"~V{a}.d[{L}]", out_field="d")
            return True
        if rest == "" and len(o) == 4 and base in ("FMLA", "FMLS"):
            dd, n, mm = self.vnum(o[1]), self.vnum(o[2]), self.vnum(o[3])
            neg = "rc_fnegs" if esz == 32 else "rc_fnegd"
            def e(L):
                nv = f"V{n}.{fld}[{L}]"
                if base == "FMLS":
                    nv = f"{neg}({nv})"
                return f"rc_{p}fma({nv}, V{mm}.{fld}[{L}], V{dd}.{fld}[{L}])"
            lanes_op(nl, e)
            return True
        if rest == "" and len(o) == 4 and base in ("MLA", "MLS"):
            dd, n, mm = self.vnum(o[1]), self.vnum(o[2]), self.vnum(o[3])
            sg = "+" if base == "MLA" else "-"
            lanes_op(nl, lambda L: f"({T})((uint64_t)V{dd}.{fld}[{L}] {sg} (uint64_t)V{n}.{fld}[{L}] * V{mm}.{fld}[{L}])")
            return True
        if rest == "_indexed":
            if base in ("FMUL", "MUL"):
                n, mm, lane = self.vnum(o[1]), self.vnum(o[2]), o[3][1]
                if base == "FMUL":
                    e = lambda L: f"rc_{p}mul(V{n}.{fld}[{L}], V{mm}.{fld}[{lane}])"
                else:
                    e = lambda L: f"({T})((uint64_t)V{n}.{fld}[{L}] * V{mm}.{fld}[{lane}])"
                if lanes == 1:
                    self.fw(o[0], e(0))
                else:
                    lanes_op(nl, e)
                return True
            if base in ("FMLA", "FMLS"):
                dd, n, mm, lane = self.vnum(o[1]), self.vnum(o[2]), self.vnum(o[3]), o[4][1]
                neg = "rc_fnegs" if esz == 32 else "rc_fnegd"
                def e(L):
                    nv = f"V{n}.{fld}[{L}]"
                    if base == "FMLS":
                        nv = f"{neg}({nv})"
                    return f"rc_{p}fma({nv}, V{mm}.{fld}[{lane}], V{dd}.{fld}[{L}])"
                if lanes == 1:
                    self.fw(o[0], e(0))
                else:
                    lanes_op(nl, e)
                return True
            return False
        if rest == "" and len(o) == 2 and base in ("FNEG", "FABS", "FSQRT", "FRINTM", "FRINTP", "NEG", "ABS",
                                                   "SCVTF", "UCVTF", "FCVTZS", "FCVTZU", "CNT"):
            a = self.vnum(o[1])
            def e(L):
                x = f"V{a}.{fld}[{L}]"
                if base == "FNEG":
                    return f"rc_fneg{'s' if esz == 32 else 'd'}({x})"
                if base == "FABS":
                    return f"rc_fabs{'s' if esz == 32 else 'd'}({x})"
                if base == "FSQRT":
                    return f"rc_{p}sqrt({x})"
                if base == "FRINTM":
                    return f"rc_frintm{'f' if esz == 32 else 'd'}({x})"
                if base == "FRINTP":
                    return f"rc_frintp{'' if esz == 32 else 'd'}({x})"
                if base == "NEG":
                    return f"({T})(0 - V{a}.{UF[esz]}[{L}])"
                if base == "ABS":
                    return f"({T})(V{a}.{sfl}[{L}] < 0 ? 0 - V{a}.{UF[esz]}[{L}] : V{a}.{UF[esz]}[{L}])"
                if base == "CNT":
                    return f"(uint8_t)__builtin_popcount(V{a}.b[{L}])"
                ft = "float" if esz == 32 else "double"
                if base == "SCVTF":
                    return f"({ft})V{a}.{sfl}[{L}]"
                if base == "UCVTF":
                    return f"({ft})V{a}.{UF[esz]}[{L}]"
                if base == "FCVTZS":
                    return f"rc_cvt_s{esz}((double)V{a}.{fld}[{L}])"
                return f"rc_cvt_u{esz}((double)V{a}.{fld}[{L}])"
            of = UF[esz] if base in ("FCVTZS", "FCVTZU") else (FF[esz] if base in ("SCVTF", "UCVTF") else None)
            if lanes == 1:
                if base in ("SCVTF", "UCVTF"):
                    self.fw(o[0], e(0))
                    return True
                return False
            lanes_op(nl, e, out_field=of)
            return True
        if rest == "_shift" and base in ("SHL", "USHR", "SSHR", "USRA", "SSRA", "SLI"):
            n, sh = self.vnum(o[-2]), o[-1][1]
            acc = self.vnum(o[1]) if base in ("USRA", "SSRA", "SLI") else None
            def e(L):
                u, s = f"V{n}.{UF[esz]}[{L}]", f"V{n}.{sfl}[{L}]"
                if base == "SHL":
                    return f"({T})({u} << {sh})"
                if base == "USHR":
                    return f"({T})({sh} >= {esz} ? 0 : {u} >> {sh % esz})"
                if base == "SSHR":
                    return f"({T})({s} >> {min(sh, esz - 1)})"
                if base == "USRA":
                    return f"({T})(V{acc}.{UF[esz]}[{L}] + ({sh} >= {esz} ? 0 : {u} >> {sh % esz}))"
                if base == "SSRA":
                    return f"({T})(V{acc}.{UF[esz]}[{L}] + ({T})({s} >> {min(sh, esz - 1)}))"
                return f"({T})((V{acc}.{UF[esz]}[{L}] & 0x{mask(sh):x}ull) | ({u} << {sh}))"
            lanes_op(nl, e, out_field=UF[esz])
            return True
        if rest == "_shift" and base in ("SSHLL", "USHLL"):
            # source lanes of esz bits from the low or high half (8h/4s/16b: high)
            n, sh = self.vnum(o[1]), o[2][1]
            hi = total == 128
            src_l = lanes  # lanes of the source arrangement
            nlo = 64 // esz
            first = nlo if hi else 0
            W = esz * 2
            fsrc = sfl if base == "SSHLL" else UF[esz]
            lanes_op(nlo, lambda L: f"({CT[W]})((({ST[W] if base == 'SSHLL' else CT[W]})V{n}.{fsrc}[{first + L}]) << {sh})",
                     out_field=UF[W])
            return True
        return False

    # explicit NEON forms
    def nv_MOVID(self, o, i):
        v = 0
        for b in range(8):
            if (o[1][1] >> b) & 1:
                v |= 0xFF << (8 * b)
        k = self.vnum(o[0])
        self.emit(f"V{k}.d[0] = 0x{v:x}ull; V{k}.d[1] = 0;")

    def nv_MOVIv2d_ns(self, o, i):
        v = 0
        for b in range(8):
            if (o[1][1] >> b) & 1:
                v |= 0xFF << (8 * b)
        k = self.vnum(o[0])
        self.emit(f"V{k}.d[0] = 0x{v:x}ull; V{k}.d[1] = 0x{v:x}ull;")

    def _movi(self, o, esz, total, inv=False, msl=False):
        imm = o[1][1]
        sh = o[2][1] if len(o) > 2 else 0
        if msl:
            e = (imm << sh) | mask(sh)
        else:
            e = imm << sh
        if inv:
            e = ~e & mask(esz)
        rep = 0
        for j in range(64 // esz):
            rep |= e << (j * esz)
        k = self.vnum(o[0])
        self.emit(f"V{k}.d[0] = 0x{rep:x}ull; V{k}.d[1] = 0x{rep if total == 128 else 0:x}ull;")

    def nv_MOVIv16b_ns(self, o, i): self._movi(o, 8, 128)
    def nv_MOVIv8b_ns(self, o, i): self._movi(o, 8, 64)
    def nv_MOVIv2i32(self, o, i): self._movi(o, 32, 64)
    def nv_MOVIv4i32(self, o, i): self._movi(o, 32, 128)
    def nv_MOVIv4i16(self, o, i): self._movi(o, 16, 64)
    def nv_MOVIv8i16(self, o, i): self._movi(o, 16, 128)
    def nv_MVNIv2i32(self, o, i): self._movi(o, 32, 64, inv=True)
    def nv_MVNIv4i32(self, o, i): self._movi(o, 32, 128, inv=True)

    def nv_FMOVv2f32_ns(self, o, i):
        v = vfp_expand(o[1][1], 32)
        k = self.vnum(o[0])
        self.emit(f"V{k}.d[0] = 0x{v | (v << 32):x}ull; V{k}.d[1] = 0;")

    def nv_FMOVv4f32_ns(self, o, i):
        v = vfp_expand(o[1][1], 32)
        k = self.vnum(o[0])
        self.emit(f"V{k}.d[0] = 0x{v | (v << 32):x}ull; V{k}.d[1] = 0x{v | (v << 32):x}ull;")

    def nv_FMOVv2f64_ns(self, o, i):
        v = vfp_expand(o[1][1], 64)
        k = self.vnum(o[0])
        self.emit(f"V{k}.d[0] = 0x{v:x}ull; V{k}.d[1] = 0x{v:x}ull;")

    def _dup_gpr(self, o, esz, lanes):
        k = self.vnum(o[0])
        r = self.t()
        self.emit(f"{{ {CT[esz]} {r} = ({CT[esz]}){self.rd(o[1])}; V{k}.d[0] = 0; V{k}.d[1] = 0;")
        self.emit(f"  for (int _l = 0; _l < {lanes}; _l++) V{k}.{UF[esz]}[_l] = {r}; }}")

    def nv_DUPv2i32gpr(self, o, i): self._dup_gpr(o, 32, 2)
    def nv_DUPv4i32gpr(self, o, i): self._dup_gpr(o, 32, 4)
    def nv_DUPv2i64gpr(self, o, i): self._dup_gpr(o, 64, 2)
    def nv_DUPv4i16gpr(self, o, i): self._dup_gpr(o, 16, 4)
    def nv_DUPv8i16gpr(self, o, i): self._dup_gpr(o, 16, 8)
    def nv_DUPv8i8gpr(self, o, i): self._dup_gpr(o, 8, 8)

    def _dup_lane(self, o, esz, lanes):
        k, n, lane = self.vnum(o[0]), self.vnum(o[1]), o[2][1]
        r = self.t()
        self.emit(f"{{ {CT[esz]} {r} = V{n}.{UF[esz]}[{lane}]; V{k}.d[0] = 0; V{k}.d[1] = 0;")
        self.emit(f"  for (int _l = 0; _l < {lanes}; _l++) V{k}.{UF[esz]}[_l] = {r}; }}")

    def nv_DUPv2i32lane(self, o, i): self._dup_lane(o, 32, 2)
    def nv_DUPv4i32lane(self, o, i): self._dup_lane(o, 32, 4)
    def nv_DUPv2i64lane(self, o, i): self._dup_lane(o, 64, 2)
    def nv_DUPi32(self, o, i): self._dup_lane(o, 32, 1)
    def nv_DUPi64(self, o, i): self._dup_lane(o, 64, 1)

    def _ins_lane(self, o, esz):
        k, dl, n, nl = self.vnum(o[0]), o[2][1], self.vnum(o[3]), o[4][1]
        self.emit(f"V{k}.{UF[esz]}[{dl}] = V{n}.{UF[esz]}[{nl}];")

    def nv_INSvi32lane(self, o, i): self._ins_lane(o, 32)
    def nv_INSvi64lane(self, o, i): self._ins_lane(o, 64)
    def nv_INSvi8lane(self, o, i): self._ins_lane(o, 8)
    def nv_INSvi16lane(self, o, i): self._ins_lane(o, 16)

    def _ins_gpr(self, o, esz):
        k, dl = self.vnum(o[0]), o[2][1]
        self.emit(f"V{k}.{UF[esz]}[{dl}] = ({CT[esz]}){self.rd(o[3])};")

    def nv_INSvi32gpr(self, o, i): self._ins_gpr(o, 32)
    def nv_INSvi64gpr(self, o, i): self._ins_gpr(o, 64)
    def nv_INSvi8gpr(self, o, i): self._ins_gpr(o, 8)
    def nv_INSvi16gpr(self, o, i): self._ins_gpr(o, 16)

    def _umov(self, o, esz):
        self.wr(o[0], f"V{self.vnum(o[1])}.{UF[esz]}[{o[2][1]}]")

    def nv_UMOVvi32(self, o, i): self._umov(o, 32)
    def nv_UMOVvi64(self, o, i): self._umov(o, 64)
    def nv_UMOVvi8(self, o, i): self._umov(o, 8)
    def nv_UMOVvi16(self, o, i): self._umov(o, 16)
    def nv_UMOVvi8_idx0(self, o, i): self._umov(o, 8)
    def nv_UMOVvi16_idx0(self, o, i): self._umov(o, 16)
    def nv_UMOVvi32_idx0(self, o, i): self._umov(o, 32)

    def nv_FADDPv2i32p(self, o, i):
        n = self.vnum(o[1])
        self.fw(o[0], f"rc_fadd(V{n}.f[0], V{n}.f[1])")

    def nv_ADDVv4i32v(self, o, i):
        n = self.vnum(o[1])
        k = self.vnum(o[0])
        self.emit(f"RC_WV(V{k}, s, (uint32_t)(V{n}.s[0] + V{n}.s[1] + V{n}.s[2] + V{n}.s[3]));")

    def _xtn(self, o, esz, hi):
        # narrows each lane of n (2*esz) to esz; xtn2 writes the high half
        d, n = self.vnum(o[0]), self.vnum(o[-1])
        cnt = 64 // esz
        r = self.t()
        self.emit(f"{{ rc_v {r} = V{n};")
        if not hi:
            self.emit(f"  V{d}.d[0] = 0; V{d}.d[1] = 0;")
        for L in range(cnt):
            self.emit(f"  V{d}.{UF[esz]}[{L + (cnt if hi else 0)}] = ({CT[esz]}){r}.{UF[esz * 2]}[{L}];")
        self.emit("}")

    def nv_XTNv4i16(self, o, i): self._xtn(o, 16, False)
    def nv_XTNv8i8(self, o, i): self._xtn(o, 8, False)
    def nv_XTNv2i32(self, o, i): self._xtn(o, 32, False)

    def nv_FCVTLv2i32(self, o, i):
        d, n = self.vnum(o[0]), self.vnum(o[1])
        r = self.t()
        self.emit(f"{{ rc_v {r}; {r}.fd[0] = rc_f2d(V{n}.f[0]); {r}.fd[1] = rc_f2d(V{n}.f[1]); V{d} = {r}; }}")

    def nv_FCVTNv2i32(self, o, i):
        d, n = self.vnum(o[0]), self.vnum(o[1])
        r = self.t()
        self.emit(f"{{ rc_v {r}; {r}.d[1] = 0; {r}.f[0] = rc_d2f(V{n}.fd[0]); {r}.f[1] = rc_d2f(V{n}.fd[1]); V{d} = {r}; }}")

    def _zip(self, o, esz, total, which):
        d, n, m = self.vnum(o[0]), self.vnum(o[1]), self.vnum(o[2])
        cnt = total // esz
        r = self.t()
        f = UF[esz]
        self.emit(f"{{ rc_v {r}; {r}.d[0] = 0; {r}.d[1] = 0;")
        for L in range(cnt):
            if which in ("ZIP1", "ZIP2"):
                base = 0 if which == "ZIP1" else cnt // 2
                src = n if L % 2 == 0 else m
                e = f"V{src}.{f}[{base + L // 2}]"
            elif which in ("UZP1", "UZP2"):
                off = 0 if which == "UZP1" else 1
                k = 2 * L + off
                e = f"V{n}.{f}[{k}]" if k < cnt else f"V{m}.{f}[{k - cnt}]"
            else:  # TRN1/TRN2
                off = 0 if which == "TRN1" else 1
                src = n if L % 2 == 0 else m
                e = f"V{src}.{f}[{(L & ~1) + off}]"
            self.emit(f"  {r}.{f}[{L}] = {e};")
        self.emit(f"  V{d} = {r}; }}")

    def nv_EXTv16i8(self, o, i):
        d, n, m, k = self.vnum(o[0]), self.vnum(o[1]), self.vnum(o[2]), o[3][1]
        r = self.t()
        self.emit(f"{{ rc_v {r}; for (int _l = 0; _l < 16; _l++) {r}.b[_l] = _l + {k} < 16 ? V{n}.b[_l + {k}] : V{m}.b[_l + {k} - 16]; V{d} = {r}; }}")

    def nv_EXTv8i8(self, o, i):
        d, n, m, k = self.vnum(o[0]), self.vnum(o[1]), self.vnum(o[2]), o[3][1]
        r = self.t()
        self.emit(f"{{ rc_v {r}; {r}.d[1] = 0; for (int _l = 0; _l < 8; _l++) {r}.b[_l] = _l + {k} < 8 ? V{n}.b[_l + {k}] : V{m}.b[_l + {k} - 8]; V{d} = {r}; }}")

    def _rev64(self, o, esz, total):
        d, n = self.vnum(o[0]), self.vnum(o[1])
        per = 64 // esz
        r = self.t()
        self.emit(f"{{ rc_v {r}; {r}.d[1] = 0;")
        for L in range(total // esz):
            src = (L // per) * per + (per - 1 - L % per)
            self.emit(f"  {r}.{UF[esz]}[{L}] = V{n}.{UF[esz]}[{src}];")
        self.emit(f"  V{d} = {r}; }}")

    def _tbl(self, o, nregs):
        d = self.vnum(o[0])
        regs = self.vtuple(o[1])
        idx = self.vnum(o[2])
        r = self.t()
        self.emit(f"{{ rc_v {r}; uint8_t _tb[{16 * nregs}];")
        for j, rg in enumerate(regs):
            self.emit(f"  memcpy(_tb + {16 * j}, &V{rg}, 16);")
        self.emit(f"  for (int _l = 0; _l < 16; _l++) {{ uint8_t _x = V{idx}.b[_l]; {r}.b[_l] = _x < {16 * nregs} ? _tb[_x] : 0; }}")
        self.emit(f"  V{d} = {r}; }}")

    def nv_TBLv16i8One(self, o, i): self._tbl(o, 1)
    def nv_TBLv16i8Two(self, o, i): self._tbl(o, 2)
    def nv_TBLv16i8Four(self, o, i): self._tbl(o, 4)

    def _ld1_lane(self, o, esz):
        k, lane = self.vnum(o[0]), o[2][1]
        self.emit(f"V{k}.{UF[esz]}[{lane}] = rc_ld{esz}({self.rd(o[3])});")

    def nv_LD1i8(self, o, i): self._ld1_lane(o, 8)
    def nv_LD1i16(self, o, i): self._ld1_lane(o, 16)
    def nv_LD1i32(self, o, i): self._ld1_lane(o, 32)
    def nv_LD1i64(self, o, i): self._ld1_lane(o, 64)

    def _st1_lane(self, o, esz):
        k, lane = self.vnum(o[0]), o[1][1]
        self.emit(f"rc_st{esz}({self.rd(o[2])}, V{k}.{UF[esz]}[{lane}]);")

    def nv_ST1i32(self, o, i): self._st1_lane(o, 32)
    def nv_ST1i16(self, o, i): self._st1_lane(o, 16)
    def nv_ST1i8(self, o, i): self._st1_lane(o, 8)
    def nv_ST1i64(self, o, i): self._st1_lane(o, 64)

    def _ld1r(self, o, esz, total, post):
        ops = o[1:] if post else o
        k = self.vnum(ops[0])
        a = self.rd(ops[1])
        r = self.t()
        self.emit(f"{{ {CT[esz]} {r} = rc_ld{esz}({a}); V{k}.d[0] = 0; V{k}.d[1] = 0;")
        self.emit(f"  for (int _l = 0; _l < {total // esz}; _l++) V{k}.{UF[esz]}[_l] = {r}; }}")
        if post:
            self.post_inc(ops[1], ops[2], esz // 8)

    def post_inc(self, base, rm, imm_bytes):
        if self.name(rm) == "xzr":
            self.wr(base, f"{self.rd(base)} + {imm_bytes}")
        else:
            self.wr(base, f"{self.rd(base)} + {self.rd(rm)}")

    def nv_LD1Rv2s(self, o, i): self._ld1r(o, 32, 64, False)
    def nv_LD1Rv4s(self, o, i): self._ld1r(o, 32, 128, False)
    def nv_LD1Rv16b(self, o, i): self._ld1r(o, 8, 128, False)
    def nv_LD1Rv8b(self, o, i): self._ld1r(o, 8, 64, False)
    def nv_LD1Rv2s_POST(self, o, i): self._ld1r(o, 32, 64, True)
    def nv_LD1Rv4s_POST(self, o, i): self._ld1r(o, 32, 128, True)

    def _ldst_n(self, o, i, ld, nregs, esz, total, post):
        """LDn / STn (multiple structures): element j of register r at address
        ((j * nregs) + r) * esz/8; LD1/ST1 of several registers are consecutive."""
        ops = o[1:] if post else o
        regs = self.vtuple(ops[0])
        if len(regs) != nregs:
            raise Unsupported(i.op)
        a = self.t()
        self.emit(f"uint64_t {a} = {self.rd(ops[1])};")
        cnt = total // esz
        f = UF[esz]
        interleave = not i.op.startswith(("LD1", "ST1"))
        if ld:
            tmp = [self.t() for _ in regs]
            for t in tmp:
                self.emit(f"rc_v {t}; {t}.d[0] = 0; {t}.d[1] = 0;")
            for r in range(nregs):
                for j in range(cnt):
                    off = ((j * nregs + r) if interleave else (r * cnt + j)) * (esz // 8)
                    self.emit(f"{tmp[r]}.{f}[{j}] = rc_ld{esz}({a} + {off});")
            for r, t in zip(regs, tmp):
                self.emit(f"V{r} = {t};")
        else:
            for r in range(nregs):
                for j in range(cnt):
                    off = ((j * nregs + r) if interleave else (r * cnt + j)) * (esz // 8)
                    self.emit(f"rc_st{esz}({a} + {off}, V{regs[r]}.{f}[{j}]);")
        if post:
            self.post_inc(ops[1], ops[2], nregs * total // 8)

    def __getattr__(self, name):
        # zips, rev64 and structure loads/stores by name
        m = re.match(r"^nv_(ZIP1|ZIP2|UZP1|UZP2|TRN1|TRN2)v(\d+)i(\d+)$", name)
        if m:
            esz, total = int(m.group(3)), int(m.group(2)) * int(m.group(3))
            return lambda o, i: self._zip(o, esz, total, m.group(1))
        m = re.match(r"^nv_REV64v(\d+)i(\d+)$", name)
        if m:
            esz, total = int(m.group(2)), int(m.group(1)) * int(m.group(2))
            return lambda o, i: self._rev64(o, esz, total)
        m = re.match(r"^nv_(LD|ST)(1|2|3|4)(One|Two|Three|Four)v(\d+)([bhsd])(_POST)?$", name)
        if m:
            nregs = {"One": 1, "Two": 2, "Three": 3, "Four": 4}[m.group(3)]
            esz = {"b": 8, "h": 16, "s": 32, "d": 64}[m.group(5)]
            total = int(m.group(4)) * esz
            if m.group(2) != "1" and int(m.group(2)) != nregs:
                raise AttributeError(name)
            return lambda o, i: self._ldst_n(o, i, m.group(1) == "LD", nregs, esz, total, bool(m.group(6)))
        raise AttributeError(name)

    # --- whole function ---------------------------------------------------------------------
    def translate(self):
        ins = self.fn.insns
        body = []
        for idx, i in enumerate(ins):
            mark = len(self.out)
            self.insn(i, idx)
            body.append((i.addr, self.out[mark:]))
            del self.out[mark:]
        last = ins[-1]
        tail_code = []
        if not (last.op in ("B", "RET", "BR", "BRK")):
            # falls through into the next function
            self.out = []
            for s in self.goto_or_leave(self.fn.end, last.addr):
                self.emit(s)
            tail_code = self.out
            self.out = []
        lines = [f"void f_{self.fn.start:x}(rc_ctx* c) {{"]
        for k in sorted(self.xs):
            lines.append(f"    uint64_t X{k} = c->x[{k}];")
        for k in sorted(self.vs):
            lines.append(f"    rc_v V{k} = c->v[{k}];")
        if self.flags:
            lines.append("    rc_flags F = c->fl;")
        lines.append("    const uint64_t ret0 = c->x[30];")
        lines.append("    (void)ret0;")
        sync_out = [f"c->x[{k}] = X{k};" for k in sorted(self.xs)] + [f"c->v[{k}] = V{k};" for k in sorted(self.vs)]
        sync_in = [f"X{k} = c->x[{k}];" for k in sorted(self.xs)] + [f"V{k} = c->v[{k}];" for k in sorted(self.vs)]
        if self.flags:
            sync_out.append("c->fl = F;")
            sync_in.append("F = c->fl;")

        def expand(s):
            ind = s[: len(s) - len(s.lstrip())]
            st = s.strip()
            if st == self.SYNC_OUT:
                return [ind + " ".join(sync_out)] if sync_out else []
            if st == self.SYNC_IN:
                return [ind + " ".join(sync_in)] if sync_in else []
            return [s]

        for addr, code in body:
            if addr in self.labels:
                lines.append(f"L_{addr:x}:;")
            for s in code:
                lines.extend(expand(s))
        for s in tail_code:
            lines.extend(expand(s))
        lines.append("}")
        return lines


class Program:
    def __init__(self, macho, starts, insns):
        self.macho = macho
        a, size, _ = macho.sections["__text"]
        text_end = a + size
        by_addr = {i.addr: k for k, i in enumerate(insns)}
        starts = sorted(s for s in starts if a <= s < text_end)
        self.funcs = []
        for j, s in enumerate(starts):
            e = starts[j + 1] if j + 1 < len(starts) else text_end
            k0, k1 = by_addr[s], by_addr.get(e, len(insns))
            self.funcs.append(Fn(s, e, insns[k0:k1]))
        self.ok_funcs = set()
        self._stubs = {}

    def stub_got(self, a):
        """The pointer an import stub at a jumps through, or None."""
        if a in self._stubs:
            return self._stubs[a]
        got = None
        raw = self.macho.read(a, 12)
        if raw:
            w0, w1, w2 = struct.unpack("<3I", raw)
            if (w0 & 0x9F00001F) == 0x90000010 and (w1 & 0xFFC003FF) == 0xF9400210 and w2 == 0xD61F0200:
                pages = ((w0 >> 29) & 3) | (((w0 >> 5) & 0x7FFFF) << 2)
                if pages & (1 << 20):
                    pages -= 1 << 21
                got = (a & ~0xFFF) + (pages << 12) + ((w1 >> 10) & 0xFFF) * 8
        self._stubs[a] = got
        return got


def setjmp_users(binary, prog):
    """Functions that call setjmp or longjmp stay on Dynarmic: a longjmp cannot land inside a C
    function's body."""
    import subprocess
    objdump = os.environ.get("LLVM_OBJDUMP", "/usr/lib/llvm-20/bin/llvm-objdump")
    out = subprocess.run([objdump, "--macho", "--indirect-symbols", binary], capture_output=True, text=True).stdout
    stubs = set()
    for line in out.splitlines():
        p = line.split()
        if len(p) >= 3 and p[0].startswith("0x") and re.match(r"^__?(sig)?(set|long)jmp$", p[2]):
            stubs.add(int(p[0], 16))
    users = set()
    for fn in prog.funcs:
        for i in fn.insns:
            if i.op in ("BL", "B") and i.addr + 4 * i.ops[0][1] in stubs:
                users.add(fn.start)
    return users


def main():
    global R
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("binary", help="the game's executable (Payload/<app>/<exe>)")
    ap.add_argument("insns", help="decode.py's pickle")
    ap.add_argument("out", help="output folder (outside the repository)")
    ap.add_argument("--slide", type=lambda s: int(s, 0), required=True,
                    help="guest address - vmaddr of the executable as the title loads it")
    ap.add_argument("--files", type=int, default=64, help="C files to split the output into")
    ap.add_argument("--only", help="comma-separated function addresses (testing)")
    ap.add_argument("--exclude", default="", help="comma-separated function addresses to leave on Dynarmic")
    args = ap.parse_args()

    import __main__
    __main__.Insn = decode.Insn
    starts, insns = pickle.load(open(args.insns, "rb"))
    R = decode.reg_names()
    macho = decode.load_macho(args.binary)
    prog = Program(macho, starts, insns)
    funcs = prog.funcs
    if args.only:
        want = {int(x, 16) for x in args.only.split(",")}
        funcs = [f for f in funcs if f.start in want]
    excl = {int(x, 16) for x in args.exclude.split(",") if x}
    excl |= setjmp_users(args.binary, prog)

    # pass 1: which functions translate at all
    reasons = collections.Counter()
    for fn in funcs:
        if fn.start in excl or not fn.insns:
            continue
        try:
            Emitter(fn, prog).translate()
            prog.ok_funcs.add(fn.start)
        except Unsupported as e:
            reasons[str(e)] += 1
    # pass 2: emit, now knowing which calls stay in C
    os.makedirs(args.out, exist_ok=True)
    ok = [fn for fn in funcs if fn.start in prog.ok_funcs]
    hdr = os.path.join(args.out, "recomp.h")
    with open(hdr, "w") as h:
        h.write("// generated by tools/recomp64/recomp64.py: game-derived, never publish\n#pragma once\n")
        h.write('#include "rt.h"\n')
        h.write(f"#define RC_SLIDE ((uint64_t)(int64_t)({args.slide}ll))\n")
        for fn in ok:
            h.write(f"void f_{fn.start:x}(rc_ctx* c);\n")
    nfiles = max(1, min(args.files, len(ok)))
    per = (len(ok) + nfiles - 1) // nfiles if ok else 0
    ninsn = 0
    for j in range(nfiles):
        part = ok[j * per:(j + 1) * per]
        with open(os.path.join(args.out, f"recomp_{j:03}.c"), "w") as f:
            f.write('#include "recomp.h"\n#pragma clang diagnostic ignored "-Wunused-label"\n\n')
            for fn in part:
                f.write("\n".join(Emitter(fn, prog).translate()) + "\n\n")
                ninsn += len(fn.insns)
    with open(os.path.join(args.out, "table.c"), "w") as f:
        f.write('#include "recomp.h"\n')
        f.write("struct rc_entry { uint64_t vm; rc_fn fn; };\n")
        f.write("const struct rc_entry rc_table[] = {\n")
        for fn in ok:
            f.write(f"    {{0x{fn.start:x}ull, f_{fn.start:x}}},\n")
        f.write("};\n")
        f.write(f"const unsigned rc_table_size = {len(ok)};\n")
        f.write(f"const int64_t rc_module_slide = {args.slide}ll;\n")
        ta, tsize, _ = macho.sections["__text"]
        h = 0xcbf29ce484222325
        for b in macho.read(ta, tsize):
            h = ((h ^ b) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
        f.write(f"const uint64_t rc_text_vm = 0x{ta:x}ull, rc_text_size = 0x{tsize:x}ull, rc_text_hash = 0x{h:x}ull;\n")
    total = sum(len(fn.insns) for fn in funcs)
    print(f"{len(ok)} of {len(funcs)} functions recompiled, {ninsn} of {total} instructions "
          f"({100.0 * ninsn / max(1, total):.1f}%)")
    with open(os.path.join(args.out, "unsupported.txt"), "w") as f:
        for k, v in reasons.most_common():
            f.write(f"{v:6} {k}\n")
    for k, v in reasons.most_common(25):
        print(f"{v:6} {k}")


if __name__ == "__main__":
    main()
