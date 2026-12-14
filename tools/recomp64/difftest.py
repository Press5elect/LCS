#!/usr/bin/env python3
# PS5_GTALCS - makes the cases of the recompiler's differential test (tests/recomp/difftest.cpp):
# samples of every opcode the game uses, each translated by recomp64.py, written with the
# instruction words to a folder outside the repository (they are the game's instructions).
# Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
import argparse, collections, os, pickle, random, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import decode  # noqa: E402
import recomp64  # noqa: E402

RET = 0xD65F03C0
MOVZ_X17_1 = 0xD2800031
SKIP = {"B", "BL", "BLR", "BR", "RET", "BRK"}


def retarget(w, op):
    """The branch word with its target moved to +8."""
    if op == "Bcc" or op.startswith("CB"):
        return (w & ~(0x7FFFF << 5)) | (2 << 5)
    if op.startswith("TB"):
        return (w & ~(0x3FFF << 5)) | (2 << 5)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("binary")
    ap.add_argument("insns")
    ap.add_argument("out")
    ap.add_argument("--slide", type=lambda s: int(s, 0), required=True)
    ap.add_argument("--per-op", type=int, default=6)
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()

    import __main__
    __main__.Insn = decode.Insn
    starts, insns = pickle.load(open(args.insns, "rb"))
    recomp64.R = decode.reg_names()
    prog = recomp64.Program(decode.load_macho(args.binary), [], [])
    by_op = collections.defaultdict(list)
    for i in insns:
        by_op[i.op].append(i)
    rnd = random.Random(args.seed)
    cases, used = [], set()
    for op, lst in sorted(by_op.items()):
        if op in SKIP:
            continue
        seen_words = set()
        pool = lst[:]
        rnd.shuffle(pool)
        n = 0
        for i in pool:
            if n >= args.per_op:
                break
            if i.word in seen_words or i.addr in used or i.addr + 4 in used or i.addr + 8 in used:
                continue
            if "x30" in i.text or "w30" in i.text:
                continue
            rw = retarget(i.word, op)
            words = [rw, MOVZ_X17_1, RET] if rw is not None else [i.word, RET]
            dec = decode.run_mc(words, i.addr)
            fn = recomp64.Fn(i.addr, i.addr + 4 * len(words), dec)
            try:
                code = recomp64.Emitter(fn, prog).translate()
            except recomp64.Unsupported:
                continue
            seen_words.add(i.word)
            for k in range(len(words)):
                used.add(i.addr + 4 * k)
            cases.append((i, words, code))
            n += 1
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, "cases.c"), "w") as f:
        f.write('#include "rt.h"\n#pragma clang diagnostic ignored "-Wunused-label"\n')
        f.write(f"#define RC_SLIDE ((uint64_t)(int64_t)({args.slide}ll))\n")
        for i, words, code in cases:
            f.write("static " + "\n".join(code) + "\n")
        f.write("struct rc_case { uint64_t pc; uint32_t words[4]; unsigned nwords; rc_fn fn; const char* text; };\n")
        f.write("const struct rc_case rc_cases[] = {\n")
        for i, words, code in cases:
            ws = ", ".join("0x%08x" % w for w in words)
            text = (i.op + " " + i.text.replace("\t", " ")).replace('"', "'")
            f.write(f'    {{(0x{i.addr:x}ull + RC_SLIDE) & 0xffffffffull, {{{ws}}}, {len(words)}, f_{i.addr:x}, "{text}"}},\n')
        f.write("};\n")
        f.write(f"const unsigned rc_ncases = {len(cases)};\n")
    print(len(cases), "cases from", len(by_op), "opcodes")


if __name__ == "__main__":
    main()
