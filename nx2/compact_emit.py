"""The lane-permute idioms the emitter writes as runs of memcpy, written as one or two statements.

The per-instruction translator (suyu's arm64_to_c.h, through a64emit) writes an EXT and a DUP (element) as copies
through two 16-byte stack buffers: an EXT by 8 bytes is five memcpys, a DUP of a lane two, and the byte splats more.
Each is a plain permutation of 16 bytes, so each has a one- or two-statement form on the two uint64_t halves of the
register (a64.h's uint64_t vreg[32][2]):

    { uint8_t _s[16],_d[16]; memcpy(_s,c->vreg[21],16); memcpy(_d,c->vreg[23],16);
      memcpy(_d+8,_s+0,8); a64_vst16(c->vreg[23],_d); }
        -> a64_vset128(c->vreg[23], c->vreg[23][0], c->vreg[21][0]);

    { uint8_t _s[16]; memcpy(_s,c->vreg[17],16); uint64_t _e=0; memcpy(&_e,_s+8,4);
      uint8_t _d[16]; memset(_d,0,16); for(int _i=0;_i<2;_i++) memcpy(_d+_i*4,&_e,4);
      a64_vst16(c->vreg[17],_d); }
        -> { uint32_t _e = (uint32_t)c->vreg[17][1]; a64_vset64(c->vreg[17], (uint64_t)_e * 0x0000000100000001ULL); }

The store stays what widen_vstores made it: one opaque 16-byte store (a64_vset128/a64_vset64, the same _mm_set_epi64x
+ A64_OPAQUE + _mm_storeu_si128 pair as a64_vst16), never two 8-byte halves -- the two-store pattern is the
store-forwarding stall that helper exists to avoid. Both halves are read as call arguments, before any store, so a
site whose source and destination are the same register is still right.

What it buys. Eight of these in ten sites are the two shapes above: 66,915 EXT-by-8 and about 40,000 DUP sites in
the game's C (1.5% of its 1.56 GB), and where a function is dense in them (one hot function is 15% of them) the
line count of that function falls by a third. The lifted C is what a person reads to find the next problem, and
what an agent pays for by the token: one line instead of five, at the sites where the reading is hardest.

What it does not buy: the compiler already turns the memcpy runs into the right moves, so the object and the
machine code are unchanged (measured: -0.6% compile time on the densest ordinary chunk, -0.4% on the hot function
split into pieces, object +55 KB on that one), and the emitted C -9.8% on that function, 1.5% over the lift.
This is not a performance change; it is a readability one. Exactness is what is tested: same bytes read, same
bytes written, on the two halves, with no float state touched.

A rewrite is text: a site whose shape is not one of the forms below is left exactly as the emitter wrote it, and
running the pass twice changes nothing the second time. A64_NO_COMPACT=1 at lift time writes the emitter's text
unchanged; the lift key holds the switch, like the other lift-time ones.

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
TYPE = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t", 8: "uint64_t"}


def _repeat(w, n):
    """n copies of a W-byte value, as an expression over _e (a uintW_t); each copy lands in its own bytes"""
    if n == 0:
        return "0"
    if n == 1:
        return "(uint64_t)_e"
    pattern = sum(1 << (8 * w * i) for i in range(n))
    return "(uint64_t)_e * 0x%016xULL" % pattern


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


def compact(text):
    """The text with every EXT-by-8 and DUP site of the forms above written short: (text, [ext, dup])"""
    n = [0, 0]

    def ext(m):
        n[0] += 1
        return _ext8(m)

    def dup(m):
        new = _dup(m)
        if new != m.group(0):
            n[1] += 1
        return new

    out = DUP.sub(dup, EXT8.sub(ext, text))
    return out, n


def main():
    gen = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.environ.get("A64_WORK", "work"), "sa", "gen")
    if os.environ.get("A64_NO_COMPACT"):
        print("compact_emit: off (A64_NO_COMPACT)", flush=True)
        return
    files = sorted(glob.glob(os.path.join(gen, "code_*.c")))
    before = after = ext = dup = 0
    for p in files:
        with open(p, encoding="utf-8", errors="replace", newline="") as f:
            text = f.read()
        new, n = compact(text)
        if n[0] or n[1]:
            with open(p, "w", encoding="utf-8", newline="") as f:
                f.write(new)
        before += len(text)
        after += len(new)
        ext += n[0]
        dup += n[1]
    print("compact_emit: %d EXT and %d DUP sites in %d files, C %.1f MB -> %.1f MB (%.1f%%)"
          % (ext, dup, len(files), before / 1e6, after / 1e6, 100.0 * (before - after) / max(1, before)), flush=True)


if __name__ == "__main__":
    main()
