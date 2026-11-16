"""The lane-permute idioms the emitter writes as runs of memcpy, written as one or two statements.

The per-instruction translator (suyu's arm64_to_c.h, through a64emit) writes a vector instruction as copies through
16-byte stack buffers: an EXT by 8 bytes is five memcpys, a DUP of a lane two, an INS of a lane three. Each is a plain
permutation of the 16 bytes of one or two vector registers, so each has a one- or two-statement form on the two uint64_t
halves of a register (a64.h's uint64_t vreg[32][2]):

    { uint8_t _s[16],_d[16]; memcpy(_s,c->vreg[21],16); memcpy(_d,c->vreg[23],16);
      memcpy(_d+8,_s+0,8); a64_vst16(c->vreg[23],_d); }
        -> a64_vset128(c->vreg[23], c->vreg[23][0], c->vreg[21][0]);

    { uint8_t _s[16]; memcpy(_s,c->vreg[17],16); uint64_t _e=0; memcpy(&_e,_s+8,4);
      uint8_t _d[16]; memset(_d,0,16); for(int _i=0;_i<2;_i++) memcpy(_d+_i*4,&_e,4);
      a64_vst16(c->vreg[17],_d); }
        -> { uint32_t _e = (uint32_t)c->vreg[17][1]; a64_vset64(c->vreg[17], (uint64_t)_e * 0x0000000100000001ULL); }

The forms below are the other shapes of the same family in the game's C, by the instruction that writes them:

    EXT by 8                     the top half of one register, the low half of another (above)
    DUP (element)                an element of one register repeated, rest zero (above)
    INS (element)                W bytes of one register moved over W bytes of another (the general EXT)
    INS (general)                the low W bytes of a general register moved over W bytes of a vector register
    DUP (general)                the low W bytes of a general register repeated over the register, rest zero
    DUP (scalar)                 one lane zero-extended into the low half, the top zeroed
    SMOV / UMOV                  one lane out into a general register
    FMOV (general -> FP)         the low W bytes of a general register, rest zeroed
    FMOV (FP -> general)         the low W bytes of a vector register, zero-extended

Each is written as the same whole-register store widen_vstores made: one opaque 16-byte store (a64_vset128/a64_vset64,
the same _mm_set_epi64x + A64_OPAQUE + _mm_storeu_si128 pair as a64_vst16), never two 8-byte halves -- the two-store
pattern is the store-forwarding stall that helper exists to avoid. The parts of a register a shape does not touch stay
reads of that register; a shape whose source and destination is the same register is still right, because both halves
are read as call arguments, before any store.

Not every shape has a short form: an instruction whose result is a computation, not a permutation, keeps the emitter's
text. That is the 342 AES sbox sites (theirs is a loop and a table lookup) and the 41,646 scalar float select, negate,
absolute-value and FP-to-FP move sites, written as a float temporary between the two memcpys (FCSEL, FNEG, FABS: the
emitted text goes through a float value, which a bit permutation must not assume). A shape whose buffers would be read
or written out of bounds is left alone too. It is a text pass: running it twice changes nothing the second time, and
A64_NO_COMPACT=1 at lift time writes the emitter's text unchanged (the lift key holds the switch, like the other
lift-time ones).

What it buys. The lifted C is what a person reads to find the next problem, and what an agent pays for by the token:
one statement instead of a memcpy run, at the sites where the reading is hardest. The compiler already turns the memcpy
runs into the right moves, so the machine code barely moves: 189,969 sites in the game's C (the 66,915 EXT and 41,487
DUP of the first two shapes, 81,567 of these), the lifted C 1564.7 MB -> 1554.7 MB, the exe 542,702,328 ->
542,969,736 B (+0.05%; main's is 543,806,840), the build 3:15 -> 3:19 (this PC's build to build spread is wider than
that: an identical second build measured 3:50, and one 24 MB chunk compiles in 53 s either way). In game, a 5+5 A/B
against main was within the spread: 89.3 -> 90.0 fps (exact permutation p = 0.43) and 43.6 -> 43.1 ms of CPU a frame
(p = 0.19). Exactness is what is tested: same bytes read, same bytes written, with no float state touched.

    python -I nx2/compact_emit.py [gen folder]
"""
import glob
import os
import re
import sys

# EXT #8: the low half of one register into the high half of another (a 16-byte window at byte 8).
EXT8 = re.compile(r"\{ uint8_t _s\[16\],_d\[16\]; memcpy\(_s,c->vreg\[(\d+)\],16\); "
                  r"memcpy\(_d,c->vreg\[(\d+)\],16\); memcpy\(_d\+8,_s\+0,8\); "
                  r"a64_vst16\(c->vreg\[(\d+)\],_d\); \}")
# DUP (element/general): an element of size W at byte S of one register repeated over L lanes of another, rest zero.
DUP = re.compile(r"\{ uint8_t _s\[16\]; memcpy\(_s,c->vreg\[(\d+)\],16\); uint64_t _e=0; "
                 r"memcpy\(&_e,_s\+(\d+),(\d+)\); uint8_t _d\[16\]; memset\(_d,0,16\); "
                 r"for\(int _i=0;_i<(\d+);_i\+\+\) memcpy\(_d\+_i\*(\d+),&_e,(\d+)\); "
                 r"a64_vst16\(c->vreg\[(\d+)\],_d\); \}")
# INS (element): W bytes at OS of one register over W bytes at OD of another (the general EXT).
INS = re.compile(r"\{ uint8_t _s\[16\],_d\[16\]; memcpy\(_s,c->vreg\[(\d+)\],16\); "
                 r"memcpy\(_d,c->vreg\[(\d+)\],16\); memcpy\(_d\+(\d+),_s\+(\d+),(\d+)\); "
                 r"a64_vst16\(c->vreg\[(\d+)\],_d\); \}")
# INS (general) with the zero register: W zero bytes over W bytes at OD of a register.
INS_ZERO = re.compile(r"\{ uint8_t _d\[16\]; memcpy\(_d,c->vreg\[(\d+)\],16\); uint64_t _e=\(uint64_t\)0; "
                      r"memcpy\(_d\+(\d+),&_e,(\d+)\); a64_vst16\(c->vreg\[(\d+)\],_d\); \}")
# INS (general): the low W bytes of a general register over W bytes at OD of a vector register.
INS_GPR = re.compile(r"\{ uint8_t _d\[16\]; memcpy\(_d,c->vreg\[(\d+)\],16\); uint64_t _e=c->x\[(\d+)\]; "
                     r"memcpy\(_d\+(\d+),&_e,(\d+)\); a64_vst16\(c->vreg\[(\d+)\],_d\); \}")
# DUP (general): the low W bytes of a general register repeated over L lanes, rest zero.
DUP_GPR = re.compile(r"\{ uint64_t _e=c->x\[(\d+)\]; uint8_t _d\[16\]; memset\(_d,0,16\); "
                     r"for\(int _i=0;_i<(\d+);_i\+\+\) memcpy\(_d\+_i\*(\d+),&_e,(\d+)\); "
                     r"a64_vst16\(c->vreg\[(\d+)\],_d\); \}")
# DUP (scalar): one lane zero-extended into the low half of a register, the top half zeroed.
DUP_SCALAR = re.compile(r"\{ uint8_t _s\[16\]; memcpy\(_s,c->vreg\[(\d+)\],16\); uint64_t _e=0; "
                        r"memcpy\(&_e,_s\+(\d+),(\d+)\); a64_vset64\(c->vreg\[(\d+)\],_e\); \}")
# UMOV: one lane out into a general register, zero-extended.
UMOV = re.compile(r"\{ uint8_t _s\[16\]; memcpy\(_s,c->vreg\[(\d+)\],16\); uint64_t _e=0; "
                  r"memcpy\(&_e,_s\+(\d+),(\d+)\); c->x\[(\d+)\]=_e; \}")
# SMOV: one lane out into a general register, sign-extended from the element width.
SMOV = re.compile(r"\{ uint8_t _s\[16\]; memcpy\(_s,c->vreg\[(\d+)\],16\); uint64_t _e=0; "
                  r"memcpy\(&_e,_s\+(\d+),(\d+)\); uint64_t _r=\(uint64_t\)\(int64_t\)\(int(\d+)_t\)_e;"
                  r"( _r &= 0x([0-9a-fA-F]+)ULL;)? c->x\[(\d+)\]=_r; \}")
# FMOV (general -> FP): the low W bytes of a general register, rest of the register zeroed.
FMOV_TO_FP = re.compile(r"\{ a64_vset64\(c->vreg\[(\d+)\],0\); "
                        r"memcpy\(&c->vreg\[(\d+)\]\[(\d+)\],&c->x\[(\d+)\],(\d+)\); \}")
# FMOV (FP -> general): the low W bytes of a vector register, zero-extended into a general one.
FMOV_TO_GPR = re.compile(r"\{ uint64_t _r=0; memcpy\(&_r,&c->vreg\[(\d+)\]\[(\d+)\],(\d+)\); c->x\[(\d+)\]=_r; \}")
TYPE = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t", 8: "uint64_t"}
KINDS = (("ext", "EXT"), ("dup", "DUP"), ("ins", "INS"), ("ins0", "INS0"), ("insg", "INSG"), ("dupg", "DUPG"),
         ("dups", "DUPS"), ("umov", "UMOV"), ("smov", "SMOV"), ("fmov_fp", "FMOV->FP"), ("fmov_gpr", "FMOV->GPR"))


def _repeat(w, n):
    """n copies of a W-byte value, as an expression over _e (a uintW_t); each copy lands in its own bytes"""
    if n == 0:
        return "0"
    if n == 1:
        return "(uint64_t)_e"
    pattern = sum(1 << (8 * w * i) for i in range(n))
    return "(uint64_t)_e * 0x%016xULL" % pattern


def _place(expr, src, n, dst):
    """n bytes of a 64-bit expression, starting at byte src of it, written at byte dst of a half"""
    if src:
        expr = "(%s >> %d)" % (expr, 8 * src)
    if n < 8 - src and n < 8 - dst:   # (a shift that leaves no extra bytes, or one that discards them, needs no mask)
        expr = "(%s & 0x%xULL)" % (expr, (1 << (8 * n)) - 1)
    if dst:
        expr = "(%s << %d)" % (expr, 8 * dst)
    return expr


def _insert(base, expr, src, n, dst):
    """a 64-bit half: base with n bytes of expr (from byte src of it) written at byte dst"""
    keep = 0xFFFFFFFFFFFFFFFF & ~(((1 << (8 * n)) - 1) << (8 * dst))
    piece = _place(expr, src, n, dst)
    return piece if keep == 0 else "((%s & 0x%xULL) | %s)" % (base, keep, piece)


def _insert_zero(base, n, dst):
    """a 64-bit half: base with n zero bytes written at byte dst"""
    keep = 0xFFFFFFFFFFFFFFFF & ~(((1 << (8 * n)) - 1) << (8 * dst))
    return "0" if keep == 0 else "(%s & 0x%xULL)" % (base, keep)


def _read_bits(src, off, w):
    """the W bytes at byte off of c->vreg[src] as a 64-bit expression, or None if that is out of bounds"""
    if w not in TYPE or off + w > 16 or (w == 8 and off % 8):
        return None
    h, sh = off // 8, (off % 8) * 8
    v = "c->vreg[%d][%d]" % (src, h)
    return v if w == 8 or not sh else "(%s >> %d)" % (v, sh)


def _read_lane(src, off, w):
    """the W bytes at byte off of c->vreg[src] as a zero-extended value, or None if that is out of bounds"""
    v = _read_bits(src, off, w)
    return v if v is None or w == 8 else "(%s)%s" % (TYPE[w], v)


def _store(dst, lo, hi):
    """the one opaque whole-register store: a64_vset64 zeroes the top half"""
    if hi == "0":
        return "a64_vset64(c->vreg[%d], %s);" % (dst, lo)
    return "a64_vset128(c->vreg[%d], %s, %s);" % (dst, lo, hi)


def _ext8(m):
    src, mid, dst = int(m.group(1)), int(m.group(2)), int(m.group(3))
    # (a64_vset128, not two halves: it is the one opaque 16-byte store widen_vstores exists for, see the module's
    #  docstring; both halves are read as arguments, before any store, so dst == mid == src is right)
    return "a64_vset128(c->vreg[%d], c->vreg[%d][0], c->vreg[%d][0]);" % (dst, mid, src)


def _dup(m):
    src, off, w, lanes, stride, width, dst = (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)),
                                             int(m.group(5)), int(m.group(6)), int(m.group(7)))
    if w != width or w != stride or w not in TYPE or off + w > 16 or lanes * w > 16 or lanes < 1:
        return m.group(0)                     # (a shape this pass does not write: left as the emitter wrote it)
    t = TYPE[w]
    shift = (off % 8) * 8
    if w == 8:
        read = "c->vreg[%d][%d]" % (src, off // 8)
    elif shift:
        read = "(%s)(c->vreg[%d][%d] >> %d)" % (t, src, off // 8, shift)
    else:
        read = "(%s)c->vreg[%d][%d]" % (t, src, off // 8)
    per = 8 // w
    lo = _repeat(w, min(lanes, per))
    hi = _repeat(w, min(lanes - min(lanes, per), per))
    if hi == "0":        # (the top half is zero: a64_vset64 stores 16 bytes with it zeroed)
        return "{ %s _e = %s; a64_vset64(c->vreg[%d], %s); }" % (t, read, dst, lo)
    if lo == hi:
        return "{ %s _e = %s; uint64_t _w = %s; a64_vset128(c->vreg[%d], _w, _w); }" % (t, read, lo, dst)
    return "{ %s _e = %s; a64_vset128(c->vreg[%d], %s, %s); }" % (t, read, dst, lo, hi)


def _ins(m):
    """INS (element): W bytes of one register moved over W bytes of another, the rest of the target kept"""
    src, dst, od, os_, w, store = (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)),
                                   int(m.group(5)), int(m.group(6)))
    if w not in TYPE or od + w > 16 or os_ + w > 16:
        return m.group(0)
    halves = []
    for h in (0, 1):
        base = "c->vreg[%d][%d]" % (dst, h)
        start, end = max(od, 8 * h), min(od + w, 8 * h + 8)
        if start >= end:
            halves.append(base)
            continue
        s = os_ + (start - od)                 # (the source byte of the first byte this half takes)
        if s // 8 != (s + end - start - 1) // 8:
            return m.group(0)                  # (a run across the source's two halves: not one of these forms)
        halves.append(_insert(base, "c->vreg[%d][%d]" % (src, s // 8), s % 8, end - start, start - 8 * h))
    return _store(store, halves[0], halves[1])


def _ins_zero(m):
    """INS (general) from the zero register: W zero bytes written over W bytes of a register"""
    src, od, w, store = int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4))
    if w not in TYPE or od + w > 16:
        return m.group(0)
    halves = []
    for h in (0, 1):
        base = "c->vreg[%d][%d]" % (src, h)
        start, end = max(od, 8 * h), min(od + w, 8 * h + 8)
        halves.append(base if start >= end else _insert_zero(base, end - start, start - 8 * h))
    return _store(store, halves[0], halves[1])


def _ins_gpr(m):
    """INS (general): the low W bytes of a general register moved over W bytes of a vector register"""
    src, gen, od, w, store = (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5)))
    if w not in TYPE or od + w > 16:
        return m.group(0)
    halves = []
    for h in (0, 1):
        base = "c->vreg[%d][%d]" % (src, h)
        start, end = max(od, 8 * h), min(od + w, 8 * h + 8)
        halves.append(base if start >= end else _insert(base, "c->x[%d]" % gen, start - od, end - start, start - 8 * h))
    return _store(store, halves[0], halves[1])


def _dup_gpr(m):
    """DUP (general): the low W bytes of a general register repeated over L lanes, the rest zero"""
    gen, lanes, stride, w, dst = (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5)))
    if w not in TYPE or w != stride or lanes < 1 or lanes * w > 16:
        return m.group(0)
    t = TYPE[w]
    read = "c->x[%d]" % gen if w == 8 else "(%s)c->x[%d]" % (t, gen)
    per = 8 // w
    lo = _repeat(w, min(lanes, per))
    hi = _repeat(w, min(lanes - min(lanes, per), per))
    if hi == "0":
        return "{ %s _e = %s; a64_vset64(c->vreg[%d], %s); }" % (t, read, dst, lo)
    if lo == hi:
        return "{ %s _e = %s; uint64_t _w = %s; a64_vset128(c->vreg[%d], _w, _w); }" % (t, read, lo, dst)
    return "{ %s _e = %s; a64_vset128(c->vreg[%d], %s, %s); }" % (t, read, dst, lo, hi)


def _dup_scalar(m):
    """DUP (scalar): one lane zero-extended into the low half, the top half zeroed"""
    src, off, w, dst = int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4))
    read = _read_lane(src, off, w)
    return m.group(0) if read is None else "a64_vset64(c->vreg[%d], %s);" % (dst, read)


def _umov(m):
    """UMOV: one lane out into a general register, zero-extended"""
    src, off, w, gen = int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4))
    read = _read_lane(src, off, w)
    return m.group(0) if read is None else "c->x[%d] = %s;" % (gen, read)


def _smov(m):
    """SMOV: one lane out into a general register, sign-extended from the element width"""
    src, off, w, bits, mask, gen = (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)),
                                    m.group(6), int(m.group(7)))
    if w not in TYPE or bits != 8 * w or w not in (1, 2, 4):
        return m.group(0)                      # (only the element widths the emitter sign-extends)
    read = _read_bits(src, off, w)
    if read is None:
        return m.group(0)
    if mask:   # (the sign-extended value masked to 32 bits: the same bits as the element zero-extended)
        return "c->x[%d] = (uint32_t)(int%d_t)%s;" % (gen, bits, read)
    return "c->x[%d] = (int%d_t)%s;" % (gen, bits, read)


def _fmov_to_fp(m):
    """FMOV (general -> FP): the low W bytes of a general register, the rest of the register zeroed"""
    dst, dst2, half, gen, w = (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5)))
    if dst != dst2 or half != 0 or w not in (4, 8):
        return m.group(0)
    return "a64_vset64(c->vreg[%d], %s);" % (dst, "c->x[%d]" % gen if w == 8 else "(uint64_t)(uint32_t)c->x[%d]" % gen)


def _fmov_to_gpr(m):
    """FMOV (FP -> general): the low W bytes of a vector register, zero-extended into a general one"""
    src, half, w, gen = int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4))
    if w not in (4, 8):
        return m.group(0)
    v = "c->vreg[%d][%d]" % (src, half)
    return "c->x[%d] = %s;" % (gen, v if w == 8 else "(uint32_t)%s" % v)


RULES = ((EXT8, _ext8), (DUP, _dup), (INS, _ins), (INS_ZERO, _ins_zero), (INS_GPR, _ins_gpr), (DUP_GPR, _dup_gpr),
         (DUP_SCALAR, _dup_scalar), (UMOV, _umov), (SMOV, _smov), (FMOV_TO_FP, _fmov_to_fp), (FMOV_TO_GPR, _fmov_to_gpr))


def compact(text):
    """The text with every site of the forms above written short: (text, {kind: sites})"""
    n = dict((k, 0) for k, _ in KINDS)
    for (rx, fn), (kind, _) in zip(RULES, KINDS):
        def sub(m, fn=fn, kind=kind):
            new = fn(m)
            if new != m.group(0):
                n[kind] += 1
            return new
        text = rx.sub(sub, text)
    return text, n


def main():
    gen = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.environ.get("A64_WORK", "work"), "sa", "gen")
    if os.environ.get("A64_NO_COMPACT"):
        print("compact_emit: off (A64_NO_COMPACT)", flush=True)
        return
    files = sorted(glob.glob(os.path.join(gen, "code_*.c")))
    before = after = 0
    n = dict((k, 0) for k, _ in KINDS)
    for p in files:
        with open(p, encoding="utf-8", errors="replace", newline="") as f:
            text = f.read()
        new, c = compact(text)
        if any(c.values()):
            with open(p, "w", encoding="utf-8", newline="") as f:
                f.write(new)
        before += len(text)
        after += len(new)
        for k in n:
            n[k] += c[k]
    print("compact_emit: %s = %d sites in %d files, C %.1f MB -> %.1f MB (%.1f%%)"
          % (", ".join("%d %s" % (n[k], label) for k, label in KINDS), sum(n.values()), len(files),
             before / 1e6, after / 1e6, 100.0 * (before - after) / max(1, before)), flush=True)


if __name__ == "__main__":
    main()
