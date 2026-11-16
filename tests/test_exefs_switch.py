"""Game-free: the mods' ExeFS patches switched at a start, the build's side (nx2/exefs_switch.py, with nx2/exefs_patches.py
collect / apply and nx2/chunks.py's line in each switched function).

A mod with ExeFS patches needed the game built again to be switched. Now the build takes the patches of every mod with
code, on or off, and translates the code they change both ways; the game picks a version when it starts. Checked here on
a made-up main (no game bytes) with made-up mods, through the build's own steps: the mods' folders and their .ips files
(collect, the plan), the lift's image (nx2/image.py's EdenImage, apply), a64-kit's Lifter, the analysis and the other
versions (install), the line at the top of each switched function (dispatch) and a64_switch.c (write). The C is then
compiled and RUN in every state of the switches, and each result is what a small interpreter of the same instructions
gives over main's bytes in that state. One case is also written as nx2/lift.py writes it (nx2/chunks.py write, then
edit_c over the chunks and a64_switch.c) and gives the same program.

The program: F (add, add, add, ret), G (tail calls F), H, K (calls F), M. The mods:
  A  a hook at F+4 into a code cave that has a conditional branch, a call of H and an adr, and goes back into F; and a
     byte of data. (What a scheme with two versions of an instruction refuses.)
  B  F's first instruction, and one of M's. So F has two switches: four states.
  C  F's third instruction: a third switch on F, past the cap.
Cases: A alone (on at the build, and off at the build: built in all the same); A and B (F in four versions, M in two,
G / H / K written once); A, B and C with C on (built in for good, as applied) and with C off (left out: F and its
versions translated without it); a mod that changes a place Longshot hooks is no switch; LONGSHOT_PATCH_SWITCH=0 (no
switches, a mod that is off left out, as before) and =on (only the mods that are on); the lift's key (a renamed mod
keeps it, a switched mod's state is in it).

python -I -B tests/test_exefs_switch.py [--cc gcc]
"""
import argparse
import contextlib
import io
import json
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from unittest import mock

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import kit  # noqa: E402,F401  (a64-kit on the path)
import a64_lift  # noqa: E402
import lift_fixes  # noqa: E402
import exefs_patches as ep  # noqa: E402
import exefs_switch as sw  # noqa: E402
import image as eden_image  # noqa: E402
import nso  # noqa: E402

BID = "00112233445566778899aabbccddeeff00112233"
BASE = eden_image.CODE_39BIT
TEXT_END, RODATA = 0x1800, 0x2000
F, G, H, K, M, CAVE, DATA = 0x100, 0x200, 0x300, 0x400, 0x500, 0x1900, 0x2100
RET = 0xD65F03C0


def add_x0(n):
    return 0x91000000 | (n << 10)


def b(pc, t):
    return 0x14000000 | (((t - pc) >> 2) & 0x3FFFFFF)


def bl(pc, t):
    return 0x94000000 | (((t - pc) >> 2) & 0x3FFFFFF)


def cbz_x1(pc, t):
    return 0xB4000001 | ((((t - pc) >> 2) & 0x7FFFF) << 5)


def mov(d, m):
    return 0xAA0003E0 | (m << 16) | d


def adr(d, pc, t):
    x = t - pc
    return 0x10000000 | ((x & 3) << 29) | (((x >> 2) & 0x7FFFF) << 5) | d


GAME = {F: add_x0(1), F + 4: add_x0(10), F + 8: add_x0(0), F + 12: RET,
        G: add_x0(100), G + 4: b(G + 4, F),
        H: add_x0(1000), H + 4: RET,
        K: mov(9, 30), K + 4: bl(K + 4, F), K + 8: add_x0(7), K + 12: mov(30, 9), K + 16: RET,
        M: add_x0(3), M + 4: add_x0(5), M + 8: RET}
MOD_A = {F + 4: b(F + 4, CAVE),
         CAVE: add_x0(20), CAVE + 4: cbz_x1(CAVE + 4, CAVE + 12), CAVE + 8: add_x0(40),
         CAVE + 12: mov(10, 30), CAVE + 16: bl(CAVE + 16, H), CAVE + 20: mov(30, 10),
         CAVE + 24: adr(2, CAVE + 24, CAVE), CAVE + 28: b(CAVE + 28, F + 8)}
MOD_B = {F: add_x0(2), M + 4: add_x0(6)}
MOD_C = {F + 8: add_x0(50)}


def need(ok, what):
    if not ok:
        raise SystemExit("test_exefs_switch: FAIL: " + what)


class FakeMain:
    """main as nso.Nso has it, as much of it as exefs_patches.Main, nx2/image.py and a64-kit's image read"""

    def __init__(self):
        self.name = "main"
        self.build_id = BID
        self.image = bytearray(0x3000)
        for off, w in GAME.items():
            struct.pack_into("<I", self.image, off, w)
        self.image[DATA] = 0x11
        self.segments = [(0, TEXT_END, ".text"), (RODATA, 0x400, ".rodata"), (0x2800, 0x800, ".data")]
        self.bss_size = 0
        self.mod0 = 0x2800
        self.image[0x2800:0x2808] = b"MOD0" + struct.pack("<i", 0x10)   # (.dynamic at 0x2810: empty)
        self.dynamic = {}
        self.relocs = []
        self.symbols = []
        self.eh_funcs = [F, G, H, K, M]

    def code_range(self):
        moff, size, _ = self.segments[0]
        return moff, moff + size


def ips(words, data=()):
    """an IPS32 file of {offset: word} and (offset, byte) pairs (the file's offsets count the 0x100-byte NSO header)"""
    out = b"IPS32"
    for off, w in sorted(words.items()):
        out += struct.pack(">IH", off + 0x100, 4) + struct.pack("<I", w)
    for off, v in data:
        out += struct.pack(">IH", off + 0x100, 1) + bytes([v])
    return out + b"EEOF"


def game_folder(tmp, name, mods, state=""):
    """a game folder with these mods ({folder: patch file's bytes}) and this longshot_mods.txt"""
    game = os.path.join(tmp, name)
    for mod, data in mods.items():
        d = os.path.join(game, "mods", mod, "exefs")
        os.makedirs(d)
        with open(os.path.join(d, BID.upper() + ".ips"), "wb") as f:
            f.write(data)
    if state:
        with open(os.path.join(game, "longshot_mods.txt"), "w", encoding="utf-8") as f:
            f.write(state)
    return game


def collect(game):
    """exefs_patches.collect over the made-up main: (the files, the log)"""
    lines = []
    real = nso.Nso
    nso.Nso = lambda _path: FakeMain()
    try:
        return ep.collect("(made up)", game, log=lines.append), lines
    finally:
        nso.Nso = real


def lifted(files, tmp):
    """a64-kit's Lifter over nx2/image.py's EdenImage of the made-up main with the files applied as the lift applies them"""
    path = os.path.join(tmp, "p.json")
    with open(path, "w", encoding="utf-8") as o:
        json.dump(files, o)
    load, old = eden_image.nso.load_exefs, os.environ.get(ep.ENV)
    eden_image.nso.load_exefs = lambda _path: [FakeMain()]
    os.environ[ep.ENV] = path
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            img = eden_image.EdenImage("(made up)")
    finally:
        eden_image.nso.load_exefs = load
        if old is None:
            del os.environ[ep.ENV]
        else:
            os.environ[ep.ENV] = old
    L = a64_lift.Lifter(img)
    L.discover()
    return L, img


def translate(keys):
    """What the translator would make of the program's plain instructions (add x0, mov, adr): no translator, no compiler
    for it"""
    texts = {}
    for key, (pc, w) in keys.items():
        if (w & 0xFFC003FF) == 0x91000000:
            texts[key] = ("    c->x[0] += %dULL;" % ((w >> 10) & 0xFFF), 0)
        elif (w & 0xFFE0FFE0) == 0xAA0003E0:
            texts[key] = ("    c->x[%d] = c->x[%d];" % (w & 31, (w >> 16) & 31), 0)
        elif (w & 0x9F000000) == 0x10000000:
            imm = ((w >> 3) & 0x1FFFFC) | ((w >> 29) & 3)
            texts[key] = ("    c->x[%d] = 0x%xULL;" % (w & 31, pc + a64_lift.sx(imm, 21)), 0)
        elif w == 0:   # (padding, where the lift walks into it: the translator has no text for it, the lift writes a trap)
            texts[key] = ("", a64_lift.a64emit.UNHANDLED)
        else:
            raise SystemExit("test_exefs_switch: no text for %08x" % w)
    return texts, set()


def run_guest(mem, entry, x1):
    """The same instructions, interpreted over mem (main's bytes from BASE): (x0, x2) when the call of entry returns"""
    x = [0] * 32
    x[1], x[30] = x1, 0xDEAD
    pc = BASE + entry
    for _ in range(1000):
        if pc == 0xDEAD:
            return x[0], x[2]
        w = struct.unpack_from("<I", mem, pc - BASE)[0]
        if (w & 0xFFC003FF) == 0x91000000:
            x[0] += (w >> 10) & 0xFFF
        elif (w & 0xFFE0FFE0) == 0xAA0003E0:
            x[w & 31] = x[(w >> 16) & 31]
        elif (w & 0x9F000000) == 0x10000000:
            x[w & 31] = pc + a64_lift.sx(((w >> 3) & 0x1FFFFC) | ((w >> 29) & 3), 21)
        elif (w & 0xFC000000) == 0x14000000:
            pc += 4 * a64_lift.sx(w & 0x3FFFFFF, 26)
            continue
        elif (w & 0xFC000000) == 0x94000000:
            x[30] = pc + 4
            pc += 4 * a64_lift.sx(w & 0x3FFFFFF, 26)
            continue
        elif (w & 0xFF00001F) == 0xB4000001:
            if x[1] == 0:
                pc += 4 * a64_lift.sx((w >> 5) & 0x7FFFF, 19)
                continue
        elif w == RET:
            pc = x[30]
            continue
        else:
            raise SystemExit("test_exefs_switch: the interpreter met %08x at %#x" % (w, pc))
        pc += 4
    raise SystemExit("test_exefs_switch: the interpreter did not return")


A64_H = r'''#include <stdint.h>
#include <string.h>
typedef struct { uint64_t x[32]; uint64_t pc; uint8_t n, z, c, v; int halted; } Ctx;
#define A64_NOESC
#define TAILCALL(f) do { f(c); return; } while (0)
void a64_trap(Ctx *c, uint64_t pc, uint32_t insn);
'''

MAIN_C = r'''#include "a64.h"
#include <stdio.h>
extern const uint32_t hos_patch_count;
extern uint8_t hos_patch_on[];
void a64_trap(Ctx *c, uint64_t pc, uint32_t insn) { (void)insn; printf("TRAP %%llx\n", (unsigned long long)pc); c->halted = 1; }
%(decls)s
static void run(const char *what, void (*f)(Ctx *), int state, uint64_t x1) {
    static Ctx c;
    memset(&c, 0, sizeof c);
    c.x[1] = x1;
    f(&c);
    printf("%%s %%d %%llu: %%llu %%llx\n", what, state, (unsigned long long)x1, (unsigned long long)c.x[0], (unsigned long long)c.x[2]);
}
int main(void) {
    printf("switches %%u\n", (unsigned)hos_patch_count);
    for (int state = 0; state < 1 << hos_patch_count; state++) {
        for (unsigned k = 0; k < hos_patch_count; k++) hos_patch_on[k] = state >> k & 1;   /* (set while it runs) */
        for (uint64_t x1 = 0; x1 < 2; x1++) { %(calls)s }
    }
    return 0;
}
'''
ENTRIES = (("G", G), ("K", K), ("M", M))


def build_and_run(cc, tmp, name, L, switch):
    """The functions as the lift writes them (the switched ones with their line), a64_switch.c, a main that calls G, K and
    M in every state: the program's output"""
    d = os.path.join(tmp, name)
    os.makedirs(d)
    keys = {}
    for body, _ in L.funcs.values():
        for pc, (k, w) in body.items():
            if k[0] == "op":
                keys.setdefault((w, pc) if a64_lift.pc_relative(w) else w, (pc, w))
    texts, _ = translate(keys)
    out, decls = [], set()
    for e in sorted(L.funcs):
        text, refs = L.emit_function(e, texts)
        if switch and e in switch.funcs:
            text, refs = sw.dispatch(switch, e, text, refs)
        out.append(text)
        decls |= set(refs)
    with open(os.path.join(d, "code.c"), "w", newline="\n") as f:
        f.write('#include "a64.h"\n' + "".join("void %s(Ctx *A64_NOESC);\n" % n for n in sorted(decls)) + "".join(out))
    sw.write(switch, d)
    with open(os.path.join(d, "a64.h"), "w", newline="\n") as f:
        f.write(A64_H)
    with open(os.path.join(d, "main.c"), "w", newline="\n") as f:
        f.write(MAIN_C % {"decls": "".join("void f_%08x(Ctx *);\n" % (BASE + e) for _, e in ENTRIES),
                          "calls": " ".join('run("%s", f_%08x, state, x1);' % (n, BASE + e) for n, e in ENTRIES)})
    exe = os.path.join(d, "prog.exe" if os.name == "nt" else "prog")
    subprocess.run([cc, "-std=gnu11", "-O1", "-I", d, os.path.join(d, "code.c"), os.path.join(d, sw.FILE),
                    os.path.join(d, "main.c"), "-o", exe], check=True)
    return subprocess.run([exe], capture_output=True, text=True, check=True, timeout=60).stdout.splitlines(), d


def through_the_lift(cc, tmp, name, L, switch):
    """The same program as nx2/lift.py writes it: nx2/chunks.py write (the functions in chunks, the switched ones with
    their line), a64_switch.c, then chunks.edit_c over both. The translator is the made-up one. The program's output"""
    import a64emit
    import chunks
    gen = os.path.join(tmp, name)
    os.makedirs(gen)

    def fake(items, batch=0):
        texts, _ = translate(dict(enumerate(items)))
        return [texts[i][0] for i in range(len(items))], [texts[i][1] for i in range(len(items))]
    with mock.patch.object(a64emit, "translate", fake), contextlib.redirect_stdout(io.StringIO()) as said:
        chunks.write(L, gen, gen, jobs=1)
        sw.write(switch, gen)
        chunks.edit_c(gen, L.stats, False, whole=False, jobs=1)
    need(any(n.startswith("code_") for n in os.listdir(gen)) and os.path.exists(os.path.join(gen, sw.FILE)),
         "the lift's files: %r\n%s" % (os.listdir(gen), said.getvalue()))
    with open(os.path.join(gen, "a64.h"), "w", newline="\n") as f:
        f.write(A64_H)
    with open(os.path.join(gen, "main.c"), "w", newline="\n") as f:
        f.write(MAIN_C % {"decls": "".join("void f_%08x(Ctx *);\n" % (BASE + e) for _, e in ENTRIES),
                          "calls": " ".join('run("%s", f_%08x, state, x1);' % (n, BASE + e) for n, e in ENTRIES)})
    exe = os.path.join(gen, "prog.exe" if os.name == "nt" else "prog")
    code = sorted(os.path.join(gen, n) for n in os.listdir(gen) if n.startswith("code_") and n.endswith(".c"))
    subprocess.run([cc, "-std=gnu11", "-O1", "-I", gen] + code + [os.path.join(gen, sw.FILE), os.path.join(gen, "main.c"),
                                                                 "-o", exe], check=True)
    return subprocess.run([exe], capture_output=True, text=True, check=True, timeout=60).stdout.splitlines()


def expected(img, switch):
    """What the program must print: each call's result by the interpreter over main's bytes in each state"""
    sets = switch.sets
    live = sorted(sets.live())
    lines = ["switches %d" % len(live)]
    for state in range(1 << len(live)):
        off = frozenset(k for i, k in enumerate(live) if not state >> i & 1) | sets.left_out()
        mem = bytearray(img.mem)
        for a in sets.at:
            mem[a - BASE] = sets.byte(a, off)
        for x1 in (0, 1):
            for n, e in ENTRIES:
                lines.append("%s %d %d: %d %x" % ((n, state, x1) + run_guest(mem, e, x1)))
    return lines


def case(cc, tmp, name, mods, state=""):
    """One build: (collect's files, the lifter, the image, the Switch, the lift's log, the program's output, its folder)"""
    files, _ = collect(game_folder(tmp, name, mods, state))
    os.makedirs(os.path.join(tmp, name + "-lift"))
    L, img = lifted(files, os.path.join(tmp, name + "-lift"))
    log = []
    switch = sw.install(L, img, log=log.append, translate=translate)
    got, d = build_and_run(cc, tmp, name + "-c", L, switch)
    need(got == expected(img, switch), "%s: the program printed\n%s\nthe interpreter gives\n%s" % (
        name, "\n".join(got), "\n".join(expected(img, switch))))
    return files, L, img, switch, log, got, d


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    for v in (sw.ENV, "HOS_MODS", "A64_LOCAL_REGS", "A64_LOCAL_FLAGS", "A64_HOT_FUNCS", "A64_DEVIRT"):
        os.environ.pop(v, None)
    lift_fixes.install()   # (as nx2/lift.py does at its start)
    a_ips, b_ips, c_ips = ips(MOD_A, [(DATA, 0xAA)]), ips(MOD_B), ips(MOD_C)
    with tempfile.TemporaryDirectory(prefix="exefs-switch-") as tmp:
        # ---- A alone, on at the build
        files, L, img, s, log, got, d = case(a.cc, tmp, "a-on", {"01-a": a_ips})
        need([f["switch"] for f in files] == [0] and files[0]["on"] and files[0]["kind"] == "code", "A's file: %r" % files)
        need(sorted(s.funcs) == [BASE + F] and s.funcs[BASE + F] == ([0], [(0, "f_%08x__s0" % (BASE + F))]),
             "A alone: the functions with versions: %r" % s.funcs)
        need(BASE + CAVE + 16 in L.funcs[BASE + F][0], "the cave is not part of F as written")
        need(got[1:4] == ["G 0 0: 111 0", "K 0 0: 18 0", "M 0 0: 8 0"] and
             got[7:10] == ["G 1 0: 1121 %x" % (BASE + CAVE), "K 1 0: 1028 %x" % (BASE + CAVE), "M 1 0: 8 0"],
             "A alone: the two states by hand: %r" % got)
        text = open(os.path.join(d, sw.FILE), encoding="utf-8").read()
        need("#define f_%08x f_%08x__s0\nvoid f_%08x(Ctx *__restrict A64_NOESC c) {" % (BASE + F, BASE + F, BASE + F) in text
             and "#undef f_%08x\n" % (BASE + F) in text, "the other version is not under its function's own head")
        need("const uint32_t hos_patch_count = 1;" in text and '"01-a"' in text and "0x%xu" % (BASE + DATA) in text,
             "a64_switch.c's tables: %s" % text[:600])
        code = open(os.path.join(d, "code.c"), encoding="utf-8").read()
        line = "{ extern uint8_t hos_patch_on[]; const unsigned _s = hos_patch_on[0]; if (_s != 1u) { if (_s == 0u) { TAILCALL(f_%08x__s0); } } }" % (BASE + F)
        need(code.count(line) == 1 and code.count("hos_patch_on") == 2, "the line at F's top, and only there: %r" % code[:400])
        key_on = ep.bytes_key(files)

        # ---- A alone, off at the build: built in all the same, the same code
        files_off, _, _, s_off, _, got_off, d_off = case(a.cc, tmp, "a-off", {"01-a": a_ips}, "off 01-a\n")
        need(files_off[0]["switch"] == 0 and not files_off[0]["on"] and files_off[0]["kind"] == "code"
             and files_off[0]["writes"] == files[0]["writes"], "A off at the build is not built in: %r" % files_off)
        need(got_off == got and open(os.path.join(d_off, "code.c")).read() == code, "A off at the build: other code than A on")
        need(ep.bytes_key(files_off) != key_on, "the lift's key does not hold a switched mod's state")
        renamed, _ = collect(game_folder(tmp, "a-renamed", {"09-other-name": a_ips}))
        need(ep.bytes_key(renamed) == key_on, "a renamed mod has another lift key")
        listed = os.path.join(tmp, "list.txt")
        ep.write_list(files_off, listed)
        need(open(listed).read().count("\n") == 1, "exefs_patches.txt lists a mod that is off")

        # ---- A and B: F has two switches
        files, L, img, s, log, got, d = case(a.cc, tmp, "a-b", {"01-a": a_ips, "02-b": b_ips})
        need([f["switch"] for f in files] == [0, 1], "A and B: the switches: %r" % files)
        fn = lambda e, bits: "f_%08x__s%d" % (BASE + e, bits)
        need(s.funcs == {BASE + F: ([0, 1], [(0, fn(F, 0)), (1, fn(F, 1)), (2, fn(F, 2))]), BASE + M: ([1], [(0, fn(M, 0))])},
             "A and B: the functions with versions: %r" % s.funcs)
        need(got[0] == "switches 2" and len(got) == 1 + 4 * 6, "A and B: four states: %r" % got)
        need(s.stats["versions"] == 4 and any("2 mods" in x and "2 functions have 4 more versions" in x for x in log),
             "A and B: the lift's line: %r" % log)
        need(through_the_lift(a.cc, tmp, "a-b-chunks", L, s) == got,
             "A and B, written by nx2/chunks.py write and edited by edit_c: another program than the functions one by one")

        # ---- a third switch on F: built in for good, as it is at the build
        files, L, img, s, log, got, d = case(a.cc, tmp, "abc-on", {"01-a": a_ips, "02-b": b_ips, "03-c": c_ips})
        need(s.sets.state == ["switch", "switch", "on"] and sorted(s.sets.live()) == [0, 1] and got[0] == "switches 2",
             "three mods on F, the third on: %r %r" % (s.sets.state, got[:1]))
        need(any("03-c is built in for good" in x for x in log), "the lift's note for the third mod: %r" % log)
        need(got[1] == "G 0 0: 161 0", "C's instruction is not in the state with A and B off: %r" % got[1])   # (100+1+10+50)
        files, L, img, s, log, got, d = case(a.cc, tmp, "abc-off", {"01-a": a_ips, "02-b": b_ips, "03-c": c_ips},
                                             "on 01-a\non 02-b\noff 03-c\n")   # (the file's order is the list's)
        need(s.sets.state == ["switch", "switch", "off"] and got[0] == "switches 2", "the third mod off: %r" % s.sets.state)
        need(any("03-c is left out of the game" in x for x in log), "the lift's note for the third mod, off: %r" % log)
        need(got[1] == "G 0 0: 111 0" and got[19] == "G 3 0: 1122 %x" % (BASE + CAVE),
             "C's instruction is in the game though it is off: %r" % got)   # (state 3: 100+2+20+1000, without C's 50)
        tables = sw.tables(s)
        # (C's one byte that differs from the game's, in F's third instruction: set back to the game's at every start)
        need('"03-c"' not in tables and "0x%xu" % (BASE + F + 9) in tables, "a mod left out: its places are not set back")

        # ---- not switched: a mod at a place Longshot hooks; the switch for all, and for the mods that are on
        game = game_folder(tmp, "plan", {"01-a": a_ips, "02-b": b_ips}, "on 01-a\noff 02-b\n")
        main, lines = ep.Main(FakeMain()), []
        made = lambda: [dict(f, writes=[list(w) for w in f["writes"]]) for f in collect(game)[0]]
        files = made()
        need([(f["switch"], f["kind"], f["on"]) for f in files] == [(0, "code", True), (1, "code", False)], "the plan: %r" % files)
        files = made()
        for f in files:
            f["kind"] = "code"
        got = sw.plan(main, files, [(M + 4, 4)], log=lines.append)
        need(got == ["01-a"] and [(f["switch"], f["kind"], f["writes"] != []) for f in files] == [(0, "code", True), (None, "off", False)]
             and any("02-b: its switch takes a build (it changes main+504" in x for x in lines),
             "a mod at a place Longshot hooks: %r %r" % (files, lines))
        os.environ[sw.ENV] = "0"
        files = made()
        need([(f["switch"], f["kind"]) for f in files] == [(None, "code"), (None, "off")] and not files[1]["writes"],
             "LONGSHOT_PATCH_SWITCH=0: %r" % files)
        need(ep.bytes_key(files) == ep.bytes_key([files[0]]), "LONGSHOT_PATCH_SWITCH=0: the lift's key is not the one without switches")
        os.environ[sw.ENV] = "on"
        files = made()
        need([(f["switch"], f["kind"]) for f in files] == [(0, "code"), (None, "off")], "LONGSHOT_PATCH_SWITCH=on: %r" % files)
        del os.environ[sw.ENV]

        # ---- a mod that writes a jump table's data: the jump's function is one of its switch's (table_touch). A stand-in
        # lifter whose one indirect jump takes its targets from a byte of data; D writes that byte, E another one
        jump, table = BASE + 0x700, BASE + DATA

        class Stand:
            funcs, hooks, plt = {}, {}, {}

            def __init__(self, img):
                self.img = img
                self.jt = {jump: (BASE + 0x700 + 4 * img.read(table, 1)[0],)}

            def jump_table(self, pc, reg):
                return [BASE + 0x700 + 4 * self.img.read(table, 1)[0]] if (pc, reg) == (jump, 16) else None

        class Bytes:
            def __init__(self, mem):
                self.mem = mem

            def read(self, addr, n):
                return bytes(self.mem[addr - BASE:addr - BASE + n])

            def word(self, pc):
                return 0xD61F0200 if pc == jump else struct.unpack_from("<I", self.mem, pc - BASE)[0]   # (br x16)

            def in_code(self, pc):
                return BASE <= pc < BASE + TEXT_END
        fake = FakeMain()
        fake.base = BASE
        fake.exefs_files = [{"mod": "d", "file": "d.ips", "hash": "0", "kind": "data", "on": True, "switch": 0, "writes": [[DATA, 3]]},
                            {"mod": "e", "file": "e.ips", "hash": "0", "kind": "data", "on": True, "switch": 1, "writes": [[DATA + 8, 9]]}]
        fake.exefs_game = {DATA: 0x11, DATA + 8: 0}
        mem = bytearray(fake.image)
        mem[DATA], mem[DATA + 8] = 3, 9
        sets = sw.Sets(fake)
        img = Bytes(mem)
        need(sw.table_touch(Stand(img), img, sets, {}) == 1 and dict(sets.touch) == {jump: {0}},
             "a jump table in data a switch writes: %r" % dict(sets.touch))
    print("PASS: ExeFS patches switched at a start: a mod's code built in on or off, each function it changes in a version a "
          "state (a cave with a branch, a call and an adr; two mods on one function; a third built in for good), run in every "
          "state against an interpreter; the plan's exceptions and the lift's key; a jump table in data a mod writes")


if __name__ == "__main__":
    main()
