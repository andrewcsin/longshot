"""Game-free: the mods' ExeFS patches switched at a start, the build's side (nx2/exefs_switch.py, with nx2/exefs_patches.py
collect / apply, nx2/image.py's entries and nx2/chunks.py write / edit_c).

A mod with ExeFS patches needed the game built again to be switched. Now the build takes the patches of every mod with
code, on or off, and translates the code they change both ways; the game picks a version when it starts. Checked here on
a made-up main (no game bytes) with made-up mods, through the build's own steps: the mods' folders and their .ips files
(collect, the plan), the lift's image (nx2/image.py's EdenImage, apply, entries), a64-kit's Lifter, the analysis and the
other versions (install), the line at the top of each switched function and a64_switch.c (write), and, for some cases,
the lift's own writing (nx2/chunks.py write, then edit_c: Longshot's edits of the lifted C, the line put in last). The C
is then compiled and RUN in every state of the switches, and each result is what a small interpreter of the same
instructions gives over main's bytes in that state.

The program: F (add, add, add, ret), G (tail calls F), H, K (calls F), M, N (calls T, which has no unwind entry: a
function only through that call), J (an indirect jump with one target), J2 (an indirect jump the lift cannot resolve),
P (keeps its return address, so a hook entered with BL can come back), and three functions at addresses Longshot's own
edits name by their head: the menus' update (a host call first in it) and the movement speed's two functions (one
found by its head, one by its head and first instruction). The mods:
  A   a hook at F+4 into a code cave with a conditional branch, a call of H and an adr, back into F; N's call of T
      replaced; a byte of data
  B   F's first instruction, and one of M's: F has two switches, four states
  C   F's third instruction (a third switch on F, past the cap), and a routine in a cave that ends in J's jump
  E   J2's instruction before its jump, so the jump resolves with E on and not with E off
  R   a hook at P+4 entered with BL whose routine goes back with B (made a RET by the build); Q writes over its end
  PT1, PT2   instructions of the three functions Longshot's edits name; both touch the menus' update

Cases, and the review finding each would have caught (longshot-dev's review of efe7a415):
- A alone, on and off at the build: the same code; N in both states (finding 3: with A off N called T, which was no
  entry any more: a trap); and with T taken from the entries by hand, A is built in for good and nothing traps;
- A saved again with its records in another order, in a renamed folder: the same key and the same a64_switch.c, which
  names no mod, file or hash (finding 1); the list has every switched file with its switch, an off mod's too;
- A and B: four states; written by the lift's own steps too, plain, with F in the hot file cut into pieces
  (nx2/split_hot.py), and with F cut as a giant for the compile (nx2/split_giants.py);
- A, B and C with C on (built in for good) and off (left out: F translated without it, and J, which C's routine
  shared a jump with, keeps its table: finding 5);
- PT1 and PT2 through the lift's steps as the supported build runs them: each host call runs once in every state, in
  the function found by head and instruction too, and in all three other versions of the menus' update (finding 2);
  and with the menus' update in a hot piece apart from the function above it (the HUD wrapper's update reached there);
- R alone is a switch and its B is a RET; with Q off beside it neither is a switch, R's B is still a RET and Q is
  left out, as before the switch (finding 4);
- E: the version of J2 with E off has no targets left from the lift (finding 8);
- jump tables: one in data a switch writes, one read through code a switch writes, one two switches write (finding 8);
- an output-size place that only a version with a mod off has does not stop the supported build (finding 9);
- the plan's exceptions, LONGSHOT_PATCH_SWITCH, the lift's key.

python -I -B tests/test_exefs_switch.py [--cc gcc]
"""
import argparse
import collections
import contextlib
import io
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from unittest import mock

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(ROOT / "tests"))
import mods_build  # noqa: E402  (write_lists: mods.json and its trust file, where acceptance is read)
import kit  # noqa: E402,F401  (a64-kit on the path)
import a64_lift  # noqa: E402
import lift_fixes  # noqa: E402
import exefs_patches as ep  # noqa: E402
import exefs_switch as sw  # noqa: E402
import image as eden_image  # noqa: E402
import nso  # noqa: E402
import hooks  # noqa: E402
import oot_patches  # noqa: E402

BID = "00112233445566778899aabbccddeeff00112233"
BASE = eden_image.CODE_39BIT
F, G, H, K, M, N, T, J, J2, P = 0x100, 0x200, 0x300, 0x400, 0x500, 0x600, 0x680, 0x700, 0x780, 0x800
TICK, SPD2, SPD3 = 0x2f1380, 0x559df0, 0x964bf0   # (f_802f1380, f_80559df0, f_80964bf0: nx2/oot_patches.py's heads)
TEXT_END, RODATA, DATA, SIZE = 0x966000, 0x967000, 0x967100, 0x969000
CAVE, CAVE2, DEAD, CAVE3 = 0x966100, 0x966200, 0x966280, 0x966300
RET, BR16, LDR = 0xD65F03C0, 0xD61F0200, 0xF9400400   # (ret; br x16; ldr x0, [x0, #8])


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
        M: add_x0(3), M + 4: add_x0(5), M + 8: RET,
        N: mov(9, 30), N + 4: bl(N + 4, T), N + 8: mov(30, 9), N + 12: RET,
        T: add_x0(500), T + 4: RET,
        J: add_x0(1), J + 4: adr(16, J + 4, J + 12), J + 8: BR16, J + 12: add_x0(3), J + 16: RET,
        J2: add_x0(1), J2 + 4: mov(16, 5), J2 + 8: BR16, J2 + 12: add_x0(3), J2 + 16: RET,
        P: mov(12, 30), P + 4: add_x0(4), P + 8: add_x0(6), P + 12: mov(30, 12), P + 16: RET,
        TICK: add_x0(1), TICK + 4: add_x0(3), TICK + 8: RET,
        SPD2: add_x0(5), SPD2 + 4: add_x0(7), SPD2 + 8: RET,
        SPD3: LDR, SPD3 + 4: add_x0(11), SPD3 + 8: RET}
EH = [F, G, H, K, M, N, J, J2, P, TICK, SPD2, SPD3]   # (not T: an entry only because N calls it)
MOD_A = {F + 4: b(F + 4, CAVE),
         CAVE: add_x0(20), CAVE + 4: cbz_x1(CAVE + 4, CAVE + 12), CAVE + 8: add_x0(40),
         CAVE + 12: mov(10, 30), CAVE + 16: bl(CAVE + 16, H), CAVE + 20: mov(30, 10),
         CAVE + 24: adr(2, CAVE + 24, CAVE), CAVE + 28: b(CAVE + 28, F + 8),
         N + 4: add_x0(9)}
MOD_B = {F: add_x0(2), M + 4: add_x0(6)}
# (C's routine at CAVE2 is a function, a BL in dead code names it, and it ends in J's adr and jump: J's jump is in two bodies)
MOD_C = {F + 8: add_x0(50), DEAD: bl(DEAD, CAVE2), CAVE2: add_x0(60), CAVE2 + 4: b(CAVE2 + 4, J + 4)}
MOD_E = {J2 + 4: adr(16, J2 + 4, J2 + 12)}
MOD_R = {P + 4: bl(P + 4, CAVE3), CAVE3: add_x0(30), CAVE3 + 4: b(CAVE3 + 4, P + 8)}
MOD_Q = {CAVE3 + 4: add_x0(77), CAVE3 + 8: b(CAVE3 + 8, P + 8)}
MOD_PT1 = {TICK: add_x0(2), SPD2 + 4: add_x0(8), SPD3 + 4: add_x0(12)}
MOD_PT2 = {TICK + 4: add_x0(4)}
ENTRIES = (("G", G), ("K", K), ("M", M), ("N", N), ("J", J), ("P", P), ("TICK", TICK), ("SPD2", SPD2), ("SPD3", SPD3))
PER = 2 * len(ENTRIES)   # (the program's lines a state)


def need(ok, what):
    if not ok:
        raise SystemExit("test_exefs_switch: FAIL: " + what)


class FakeMain:
    """main as nso.Nso has it, as much of it as exefs_patches.Main, nx2/image.py and a64-kit's image read"""

    def __init__(self):
        self.name = "main"
        self.build_id = BID
        self.image = bytearray(SIZE)
        for off, w in GAME.items():
            struct.pack_into("<I", self.image, off, w)
        self.image[DATA] = 0x11
        self.segments = [(0, TEXT_END, ".text"), (RODATA, 0x400, ".rodata"), (0x968000, 0x800, ".data")]
        self.bss_size = 0
        self.mod0 = 0x968000
        self.image[0x968000:0x968008] = b"MOD0" + struct.pack("<i", 0x10)   # (.dynamic at +0x10: empty)
        self.dynamic = {}
        self.relocs = []
        self.symbols = []
        self.eh_funcs = list(EH)

    def code_range(self):
        moff, size, _ = self.segments[0]
        return moff, moff + size


def ips(words, data=(), reverse=False):
    """an IPS32 file of {offset: word} and (offset, byte) pairs (the file's offsets count the 0x100-byte NSO header);
    reverse: the same records the other way round (another file, the same writes)"""
    records = [struct.pack(">IH", off + 0x100, 4) + struct.pack("<I", w) for off, w in sorted(words.items())]
    records += [struct.pack(">IH", off + 0x100, 1) + bytes([v]) for off, v in data]
    return b"IPS32" + b"".join(reversed(records) if reverse else records) + b"EEOF"


def game_folder(tmp, name, mods, state="", module=()):
    """a game folder with these mods ({folder: patch file's bytes}) and this order ("on <name>" / "off <name>" lines; none:
    every mod on, by name), written as its mods.json with each mod's code accepted (the Mods tab's warning: the build takes a
    mod's code only so, on or off). module: mods that also ship a code module (exefs/subsdk0)"""
    game = os.path.join(tmp, name)
    for mod, data in mods.items():
        d = os.path.join(game, "mods", mod, "exefs")
        os.makedirs(d)
        with open(os.path.join(d, BID.upper() + ".ips"), "wb") as f:
            f.write(data)
        if mod in module:
            with open(os.path.join(d, "subsdk0"), "wb") as f:
                f.write(b"NSO0 made up")
    lines = [line.split(" ", 1) for line in (state or "".join("on %s\n" % m for m in sorted(mods))).splitlines()]
    mods_build.write_lists(os.path.join(game, "mods.json"), [
        {"id": "local/" + name, "enabled": how == "on", "accepted": ep.code_hash(os.path.join(game, "mods", name))}
        for how, name in lines])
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


def lifted(files, tmp, without=()):
    """a64-kit's Lifter over nx2/image.py's EdenImage of the made-up main with the files applied as the lift applies them.
    without: entries taken away by hand before the lift (what the image's own steps would not have found)"""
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
    img.entries -= {BASE + e for e in without}
    L = a64_lift.Lifter(img)
    L.discover()
    return L, img


def translate(keys):
    """What the translator would make of the program's plain instructions (add x0, mov, adr, ldr x0): no translator, no
    compiler for it"""
    texts = {}
    for key, (pc, w) in keys.items():
        if (w & 0xFFC003FF) == 0x91000000:
            texts[key] = ("    c->x[0] += %dULL;" % ((w >> 10) & 0xFFF), 0)
        elif (w & 0xFFE0FFE0) == 0xAA0003E0:
            texts[key] = ("    c->x[%d] = c->x[%d];" % (w & 31, (w >> 16) & 31), 0)
        elif (w & 0x9F000000) == 0x10000000:
            imm = ((w >> 3) & 0x1FFFFC) | ((w >> 29) & 3)
            texts[key] = ("    c->x[%d] = 0x%xULL;" % (w & 31, pc + a64_lift.sx(imm, 21)), 0)
        elif w == LDR:   # (the text nx2/oot_patches.py's SPEED_PLACES[3] looks for after f_80964bf0's head)
            texts[key] = ("    c->x[0]=recomp_load64(c,c->x[0] + 8);", 0)
        elif w == 0:   # (padding, where the lift walks into it: the translator has no text for it, the lift writes a trap)
            texts[key] = ("", a64_lift.a64emit.UNHANDLED)
        else:
            raise SystemExit("test_exefs_switch: no text for %08x" % w)
    return texts, set()


def load64(a):
    return (a * 3 + 1) & 0xFFFFFFFFFFFFFFFF   # (the made-up memory: the same in the C and in the interpreter)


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
        elif w == LDR:
            x[0] = load64(x[0] + 8)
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
        elif w == BR16:
            pc = x[16]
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
typedef void (*A64Fn)(Ctx *);
#define TAILCALL(f) do { f(c); return; } while (0)
#define A64_IJUMP(c, t) a64_trap(c, t, 1)
void a64_trap(Ctx *c, uint64_t pc, uint32_t insn);
static inline uint64_t recomp_load64(Ctx *c, uint64_t a) { (void)c; return a * 3 + 1; }
'''

# (the hook sites finding 2 places, as the game's site table places Longshot's own hooks (nx2/hooks.py): the menus' update
# at its entry, the speed's two functions after their second instruction; on, their callbacks counted)
PORT_SITES = (("port.menuTick", TICK, "entry", 0), ("port.speed2", SPD2, "after", 4), ("port.speed3", SPD3, "after", 4))
MAIN_C = r'''#include "a64.h"
#include <stdio.h>
extern const uint32_t hos_patch_count;
extern uint8_t hos_patch_on[];
static int ticks, speeds;
void a64_trap(Ctx *c, uint64_t pc, uint32_t insn) { (void)insn; printf("TRAP %%llx\n", (unsigned long long)pc); c->halted = 1; }
static int tick_site(Ctx *c) { (void)c; ticks++; return 0; }
static int speed_site(Ctx *c) { (void)c; speeds++; return 0; }
void hos_gameplay_hud_screen(Ctx *c, A64Fn update) { update(c); }   /* (nx2/oot_patches.py: main's HUD wrapper of the menus' update) */
volatile uint8_t hos_site_on_port_menuTick = 1, hos_site_on_port_speed2 = 1, hos_site_on_port_speed3 = 1;
int (*volatile hos_site_fn_port_menuTick)(Ctx *) = tick_site;
int (*volatile hos_site_fn_port_speed2)(Ctx *) = speed_site;
int (*volatile hos_site_fn_port_speed3)(Ctx *) = speed_site;
%(decls)s
static void run(const char *what, void (*f)(Ctx *), int state, uint64_t x1) {
    static Ctx c;
    memset(&c, 0, sizeof c);
    c.x[1] = x1;
    ticks = speeds = 0;
    f(&c);
    printf("%%s %%d %%llu: %%llu %%llx %%d %%d\n", what, state, (unsigned long long)x1, (unsigned long long)c.x[0],
           (unsigned long long)c.x[2], ticks, speeds);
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


def switch_text(d):
    """a64_switch.c and the a64_switch_<n>.c beside it (each the n-th other version of the switched functions), as one text"""
    return "".join(open(p, encoding="utf-8").read() for p in sw.files(d))


def compile_and_run(cc, d, sources):
    with open(os.path.join(d, "a64.h"), "w", newline="\n") as f:
        f.write(A64_H)
    with open(os.path.join(d, "main.c"), "w", newline="\n") as f:
        f.write(MAIN_C % {"decls": "".join("void f_%08x(Ctx *);\n" % (BASE + e) for _, e in ENTRIES),
                          "calls": " ".join('run("%s", f_%08x, state, x1);' % (n, BASE + e) for n, e in ENTRIES)})
    exe = os.path.join(d, "prog.exe" if os.name == "nt" else "prog")
    subprocess.run([cc, "-std=gnu11", "-O1", "-Werror=implicit-function-declaration", "-I", d] + sources +
                   sw.files(d) + [os.path.join(d, "main.c"), "-o", exe], check=True)
    return subprocess.run([exe], capture_output=True, text=True, check=True, timeout=60).stdout.splitlines()


def build_and_run(cc, tmp, name, L, switch):
    """The functions as the lift writes them, one by one (the switched ones with their line and their versions declared),
    a64_switch.c, a main that calls the program's functions in every state: (the program's output, its folder)"""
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
        text, refs = sw.written(switch, e, *L.emit_function(e, texts))   # (as nx2/chunks.py write: the build's state as written)
        out.append(text)
        decls |= set(refs)
    sw.write(switch, d)
    code = sw.add_lines('#include "a64.h"\n' + "".join("void %s(Ctx *A64_NOESC);\n" % n for n in sorted(decls)) + "".join(out),
                        sw.lines(d))
    with open(os.path.join(d, "code.c"), "w", newline="\n") as f:
        f.write(code)
    return compile_and_run(cc, d, [os.path.join(d, "code.c")]), d


def through_the_lift(cc, tmp, name, L, switch, supported=False, hot=(), giants=()):
    """The same program as nx2/lift.py writes it: nx2/chunks.py write (the functions in chunks), a64_switch.c, then
    chunks.edit_c over both (supported: as the supported build's lift, Longshot's own edits all tried). The translator is
    the made-up one. hot: functions for the hot file, which nx2/split_hot.py then cuts in two; giants: functions the
    compile's cut is made on (nx2/split_giants.py). (The program's output, what the steps printed, the folder)"""
    import a64emit
    import chunks
    import split_giants
    import split_hot
    gen = os.path.join(tmp, name)
    os.makedirs(gen)

    def fake(items, batch=0):
        texts, _ = translate(dict(enumerate(items)))
        return [texts[i][0] for i in range(len(items))], [texts[i][1] for i in range(len(items))]
    env = {}
    if hot:
        with open(os.path.join(tmp, name + "-hot.txt"), "w") as f:
            f.write("".join("f_%08x\n" % (BASE + e) for e in hot))
        env = {"A64_HOT_FUNCS": os.path.join(tmp, name + "-hot.txt"), "A64_HOT_CHUNK": "1"}
    with mock.patch.object(a64emit, "translate", fake), mock.patch.dict(os.environ, env), \
            contextlib.redirect_stdout(io.StringIO()) as said:
        chunks.write(L, gen, gen, jobs=1)
        sw.write(switch, gen)
        chunks.edit_c(gen, L.stats, supported, whole=False, jobs=1)
        if hot:
            split_hot.split(gen, 2, None)
    code = sorted(os.path.join(gen, n) for n in os.listdir(gen) if n.startswith("code_") and n.endswith(".c"))
    need(code and os.path.exists(os.path.join(gen, sw.FILE)), "the lift's files: %r\n%s" % (os.listdir(gen), said.getvalue()))
    if hot:
        need(any("code_hot_" in c for c in code), "the hot file was not cut: %r" % code)
    if giants:
        # (and their versions, a64_switch_<n>.c, one version of a function a file, as nx2/build.py compiles them: with the
        # chunks' flags, so cut the same way; two versions in one file would give two pieces of one name)
        cut, want = 0, len(giants)
        for c in code + sw.files(gen)[1:]:
            with open(c, encoding="utf-8", newline="") as f:
                text = f.read()
            if c not in code:
                # (a version with a label to cut at: one a mod's patch made straight code, a return early, has none, and
                # split_giants leaves it whole as it would any function that small)
                for e in giants:
                    at = text.find("#define f_%08x " % (BASE + e))
                    want += at >= 0 and re.search(r"^L_\w+:;$", text[at:text.find("\n}\n", at)], re.M) is not None
            out, st = split_giants.split_text(text, piece_kb=0, only={"f_%08x" % (BASE + e) for e in giants})
            cut += st["functions_split"]
            with open(c, "w", encoding="utf-8", newline="") as f:
                f.write(out)
        need(cut == want > len(giants), "the compile's cut was made on %d of %d functions and versions" % (cut, want))
    return compile_and_run(cc, gen, code), said.getvalue(), gen


def expected(img, switch, hooked=False):
    """What the program must print: each call's result by the interpreter over main's bytes in each state. hooked:
    Longshot's edits were made (one host call a call of the functions they name)"""
    sets = switch.sets if switch else None
    live = sorted(sets.live()) if sets else []
    lines = ["switches %d" % len(live)]
    for state in range(1 << len(live)):
        mem = bytearray(img.mem)
        if sets:
            off = frozenset(k for i, k in enumerate(live) if not state >> i & 1) | sets.left_out()
            for a in sets.at:
                mem[a - BASE] = sets.byte(a, off)
        for x1 in (0, 1):
            for n, e in ENTRIES:
                lines.append("%s %d %d: %d %x %d %d" % ((n, state, x1) + run_guest(mem, e, x1) +
                                                        (int(hooked and n == "TICK"), int(hooked and n in ("SPD2", "SPD3")))))
    return lines


def case(cc, tmp, name, mods, state="", without=(), prepare=None, hooked=False):
    """One build: (collect's files, the lifter, the image, the Switch, the lift's log, the program's output, its folder).
    prepare(L): before the switches are made, as nx2/lift.py places the hook sites (hooks.apply) before
    exefs_switch.install; hooked: the program's counts with them (expected)"""
    files, said = collect(game_folder(tmp, name, mods, state))
    os.makedirs(os.path.join(tmp, name + "-lift"))
    L, img = lifted(files, os.path.join(tmp, name + "-lift"), without)
    if prepare:
        prepare(L)
    log = list(said)
    switch = sw.install(L, img, log=log.append, translate=translate)
    got, d = build_and_run(cc, tmp, name + "-c", L, switch)
    need(got == expected(img, switch, hooked), "%s: the program printed\n%s\nthe interpreter gives\n%s" % (
        name, "\n".join(got), "\n".join(expected(img, switch, hooked))))
    return files, L, img, switch, log, got, d


def stand_in(table_at, mem):
    """A lifter with one indirect jump whose target is a byte of main (at table_at), for table_touch"""
    jump = BASE + 0x900

    class Bytes:
        def read(self, addr, n):
            return bytes(mem[addr - BASE:addr - BASE + n])

        def word(self, pc):
            return BR16 if pc == jump else struct.unpack_from("<I", mem, pc - BASE)[0]

        def in_code(self, pc):
            return BASE <= pc < BASE + TEXT_END

    class Stand:
        funcs, hooks, plt = {}, {}, {}

        def __init__(self, img):
            self.img = img
            self.jt = {jump: (BASE + 0x900 + 4 * img.read(BASE + table_at, 1)[0],)}

        def jump_table(self, pc, reg):
            return [BASE + 0x900 + 4 * self.img.read(BASE + table_at, 1)[0]] if (pc, reg) == (jump, 16) else None
    img = Bytes()
    return Stand(img), img, jump


def sets_of(writes):
    """exefs_switch.Sets for switches that each write these (offset, byte) pairs, in the list's order, and the image's
    bytes with all of them on"""
    fake = FakeMain()
    fake.base = BASE
    fake.exefs_files = [{"mod": "m%d" % k, "file": "f.ips", "hash": "0", "kind": "code", "on": True, "switch": k,
                         "writes": [list(w) for w in ws]} for k, ws in enumerate(writes)]
    fake.exefs_game = {o: fake.image[o] for ws in writes for o, _ in ws}
    mem = bytearray(fake.image)
    for ws in writes:
        for o, v in ws:
            mem[o] = v
    return sw.Sets(fake), mem


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    for v in (sw.ENV, "HOS_MODS", "A64_LOCAL_REGS", "A64_LOCAL_FLAGS", "A64_HOT_FUNCS", "A64_HOT_CHUNK", "A64_DEVIRT"):
        os.environ.pop(v, None)
    lift_fixes.install()   # (as nx2/lift.py does at its start)
    a_ips, b_ips, c_ips = ips(MOD_A, [(DATA, 0xAA)]), ips(MOD_B), ips(MOD_C)
    fn = lambda e, bits: "f_%08x__s%d" % (BASE + e, bits)
    with tempfile.TemporaryDirectory(prefix="exefs-switch-") as tmp:
        # ---- A alone, on at the build
        files, L, img, s, log, got, d = case(a.cc, tmp, "a-on", {"01-a": a_ips})
        need([f["switch"] for f in files] == [0] and files[0]["on"] and files[0]["kind"] == "code", "A's file: %r" % files)
        need(s.funcs == {BASE + F: ([0], [(0, fn(F, 0))], 1), BASE + N: ([0], [(0, fn(N, 0))], 1)} and not s.swap,
             "A alone: the functions with versions: %r" % s.funcs)
        need(BASE + CAVE + 16 in L.funcs[BASE + F][0], "the cave is not part of F as written")
        need(got[1:5] == ["G 0 0: 111 0 0 0", "K 0 0: 18 0 0 0", "M 0 0: 8 0 0 0", "N 0 0: 500 0 0 0"] and
             got[1 + PER:5 + PER] == ["G 1 0: 1121 %x 0 0" % (BASE + CAVE), "K 1 0: 1028 %x 0 0" % (BASE + CAVE), "M 1 0: 8 0 0 0",
                                      "N 1 0: 9 0 0 0"], "A alone: the two states by hand: %r" % got)
        # (finding 3: T is a function only because N calls it, and A replaces that call: with A off N must still reach T)
        need(BASE + T in L.funcs and not any("TRAP" in x for x in got), "N's call of T with A off: %r" % got)
        text = switch_text(d)
        need("#define f_%08x f_%08x__s0\nvoid f_%08x(Ctx *__restrict A64_NOESC c) {" % (BASE + F, BASE + F, BASE + F) in text
             and "#undef f_%08x\n" % (BASE + F) in text, "the other version is not under its function's own head")
        need("const uint32_t hos_patch_count = 1;" in text and "0x%xu" % DATA in text and "hos_patch_base = 0x%xull;" % BASE in text, "a64_switch.c's tables: %s" % text[:600])
        code = open(os.path.join(d, "code.c"), encoding="utf-8").read()
        line = "{ extern uint8_t hos_patch_on[]; const unsigned _s = hos_patch_on[0]; if (_s != 1u) { if (_s == 0u) { TAILCALL(f_%08x__s0); } } }" % (BASE + F)
        head = "void f_%08x(Ctx *__restrict A64_NOESC c) {\n" % (BASE + F)
        need(code.count(head + line) == 1 and code.count("hos_patch_on") == 4, "the line right after F's head, and N's: %r" % code[:400])
        need(sw.add_lines(code, sw.lines(d)) == code and sw.add_lines(sw.strip_lines(code), sw.lines(d)) == code
             and "hos_patch_on" not in sw.strip_lines(code), "the lines taken out and put in again give another text")
        key_on = ep.bytes_key(files)

        # ---- A alone, off at the build: built in all the same, the same code
        files_off, L_off, _, s_off, _, got_off, d_off = case(a.cc, tmp, "a-off", {"01-a": a_ips}, "off 01-a\n")
        need(files_off[0]["switch"] == 0 and not files_off[0]["on"] and files_off[0]["kind"] == "code"
             and files_off[0]["writes"] == files[0]["writes"], "A off at the build is not built in: %r" % files_off)
        # (review point 1: the function as written is the state the mods are in at the build, here A off: the chunks and the
        # hot file hold the game's own F and N, and the lift's text with A on is the version in a64_switch.c)
        code_off = open(os.path.join(d_off, "code.c")).read()
        need(got_off == got, "A off at the build: another program than A on")
        need(s_off.funcs == {BASE + F: ([0], [(1, fn(F, 1))], 0), BASE + N: ([0], [(1, fn(N, 1))], 0)} and set(s_off.swap) == {BASE + F, BASE + N},
             "A off at the build: the functions are not written with A off: %r" % s_off.funcs)
        line_off = "{ extern uint8_t hos_patch_on[]; const unsigned _s = hos_patch_on[0]; if (_s != 0u) { if (_s == 1u) { TAILCALL(f_%08x__s1); } } }" % (BASE + F)
        text_off = switch_text(d_off)
        need(code_off.count(head + line_off) == 1 and "f_%08x__s0" % (BASE + F) not in code_off + text_off
             and "#define f_%08x f_%08x__s1\nvoid f_%08x(" % (BASE + F, BASE + F, BASE + F) in text_off
             and code_off.count(head) == 1 and text_off.count("void f_%08x(" % (BASE + CAVE)) == 0,
             "A off at the build: F as written is not the game's own, or A's F is not the version __s1:\n%s" % code_off[:600])
        need(s_off.texts[fn(F, 1)].count("#define f_%08x" % (BASE + F)) == 1, "the lift's own F (A on) is not one version")
        through, _, _ = through_the_lift(a.cc, tmp, "a-off-chunks", L_off, s_off)
        need(through == got, "A off at the build, written by nx2/chunks.py write and edit_c: another program")
        # (review suggestion and spec 5.4: profiles with the same code mods share one build. A switched mod's state is not in
        # the lift's key: the same key, and a kept translation runs A off from its version in a64_switch.c)
        need(ep.bytes_key(files_off) == key_on, "the lift's key holds a switched mod's state: a switch and a build translate again")
        listed = os.path.join(tmp, "list.txt")
        ep.write_list(files_off, listed)
        need(open(listed).read().splitlines()[1:] == ["01-a\t%s.ips\t%s\tcode+switch0\t" % (BID.upper(), files_off[0]["hash"])],
             "exefs_patches.txt does not list a switched mod that is off with its switch: %r" % open(listed).read())

        # ---- finding 1: the same writes from another file (its records the other way round) in a renamed folder: the lift's
        # key is the same, so the translated game is kept, and what the lift wrote must be the same too
        again, _, _, s_again, _, got_again, d_again = case(a.cc, tmp, "a-again", {"09-other-name": ips(MOD_A, [(DATA, 0xAA)], reverse=True)})
        need(again[0]["hash"] != files[0]["hash"] and again[0]["writes"] == files[0]["writes"] and ep.bytes_key(again) == key_on,
             "the same writes from another file: the key %s, not %s" % (ep.bytes_key(again), key_on))
        need(switch_text(d_again) == text and got_again == got,
             "the lift's key is the same and a64_switch.c is not: a kept translation would not fit the mod")
        need("01-a" not in text and BID.upper() not in text and files[0]["hash"] not in text, "a64_switch.c names a mod, a file or a hash")

        # ---- with T no entry (taken away by hand: what entries() cannot see), A is built in for good and no state traps
        _, _, _, s_g, log_g, got_g, _ = case(a.cc, tmp, "a-guard", {"01-a": a_ips}, without=[T])
        need(s_g.sets.state == ["on"] and got_g[0] == "switches 0" and got_g[4] == "N 0 0: 9 0 0 0"
             and any("would stop at main+%X with 01-a off" % (N + 4) in x and "01-a is built in for good" in x for x in log_g),
             "a version that would trap: %r %r %r" % (s_g.sets.state, got_g[:5], log_g))

        # ---- A and B: F has two switches
        files, L, img, s, log, got, d = case(a.cc, tmp, "a-b", {"01-a": a_ips, "02-b": b_ips})
        # (the switches are numbered by the first byte each writes, not by the list: B (F) is 0, A (F+4) is 1)
        need([f["switch"] for f in files] == [1, 0], "A and B: the switches: %r" % files)
        need(s.funcs == {BASE + F: ([0, 1], [(0, fn(F, 0)), (1, fn(F, 1)), (2, fn(F, 2))], 3), BASE + M: ([0], [(0, fn(M, 0))], 1),
                         BASE + N: ([1], [(0, fn(N, 0))], 1)}, "A and B: the functions with versions: %r" % s.funcs)
        need(got[0] == "switches 2" and len(got) == 1 + 4 * PER, "A and B: four states: %r" % got)
        need(s.stats["versions"] == 5 and any("2 mods" in x and "3 functions have 5 more versions" in x for x in log),
             "A and B: the lift's line: %r" % log)
        # (written by the lift's own steps: plain; F, K and M in the hot file, cut in two; F cut for the compile)
        for name, kw in (("a-b-chunks", {}), ("a-b-hot", {"hot": (F, K, M)}), ("a-b-giants", {"giants": (F,)})):
            through, said, gen = through_the_lift(a.cc, tmp, name, L, s, **kw)
            need(through == got, "A and B, %s: written by nx2/chunks.py write and edit_c: another program\n%s" % (name, "\n".join(through)))

        # ---- a third switch on F: built in for good, as it is at the build
        abc = {"01-a": a_ips, "02-b": b_ips, "03-c": c_ips}
        files, L, img, s, log, got, d = case(a.cc, tmp, "abc-on", abc)
        need(s.sets.state == ["switch", "switch", "on"] and sorted(s.sets.live()) == [0, 1] and got[0] == "switches 2",
             "three mods on F, the third on: %r %r" % (s.sets.state, got[:1]))
        need(any("03-c is built in for good" in x for x in log), "the lift's note for the third mod: %r" % log)
        need(got[1] == "G 0 0: 161 0 0 0", "C's instruction is not in the state with A and B off: %r" % got[1])   # (100+1+10+50)
        files, L, img, s, log, got, d = case(a.cc, tmp, "abc-off", abc, "on 01-a\non 02-b\noff 03-c\n")   # (the file's order is the list's)
        need(s.sets.state == ["switch", "switch", "off"] and got[0] == "switches 2", "the third mod off: %r" % s.sets.state)
        need(any("03-c left out of the game" in x for x in log), "the lift's note for the third mod, off: %r" % log)
        need(got[1] == "G 0 0: 111 0 0 0" and got[1 + 3 * PER] == "G 3 0: 1122 %x 0 0" % (BASE + CAVE),
             "C's instruction is in the game though it is off: %r" % got)   # (state 3: 100+2+20+1000, without C's 50)
        # (finding 5: C's routine held J's jump; left out, its walk no longer reaches it, and J must keep its table)
        need(L.jt.get(BASE + J + 8) == [BASE + J + 12] and got[5] == "J 0 0: 4 0 0 0",
             "J's jump lost its table when C was left out: %r %r" % (L.jt.get(BASE + J + 8), got[5]))
        tables = sw.tables(s)
        # (C's one byte that differs from the game's, in F's third instruction: set back to the game's at every start)
        need("0x%xu" % (F + 9) in tables and "hos_patch_plan[] = {0, 1, %d}" % sw.LEFT_OUT in tables,
             "a mod left out: its places are not set back, or the plan does not say it: %s" % tables[:400])

        # ---- finding 2: Longshot's own hooks (the hook sites, nx2/hooks.py, which took the place of nx2/oot_patches.py's
        # edits of the lifted C) on functions two mods switch. Each hook must run once a call, in every state: the versions
        # are emitted with the sites' hooks as the function is, and the function as written dispatches before its own
        sites = hooks.parse_table('format = 1\nbuild = "%s"\n' % BID + "".join(
            '[[site]]\nname = "%s"\ndoc = "d"\nfunction = "f_%08x"\n%ssignature = "d503201f"\nshape = "event"\n'
            'thread = "worker"\n' % (n, BASE + e, 'at = "after"\noffset = %d\n' % o if at == "after" else "")
            for n, e, at, o in PORT_SITES), "port", BID)
        place = lambda L: hooks.place(sites, L, {n: BASE + e for n, e, _, _ in PORT_SITES}, log=lambda *_: None)  # noqa: E731
        with mock.patch.object(a64_lift.Lifter, "emit_function", a64_lift.Lifter.emit_function), \
                mock.patch.object(hooks, "_installed", False):
            hooks.install()   # (the wrapper nx2/lift.py installs, undone after this block)
            files, L, img, s, log, got, d = case(a.cc, tmp, "port", {"01-pt1": ips(MOD_PT1), "02-pt2": ips(MOD_PT2)},
                                                 prepare=place, hooked=True)
            need(s.funcs[BASE + TICK][0] == [0, 1] and len(s.funcs[BASE + TICK][1]) == 3 and BASE + SPD2 in s.funcs
                 and BASE + SPD3 in s.funcs, "the functions Longshot's hooks are in are not switched: %r" % s.funcs)
            through, said, gen = through_the_lift(a.cc, tmp, "port-chunks", L, s, supported=True)
            # (the menus' update in the hot file after P, which nx2/split_hot.py puts in the other piece: text between two
            # functions goes with the one above it, so the HUD wrapper's update is declared inside the wrapper and defined
            # where any piece can call it. #1937's build lost it: code_hot_5's "undeclared identifier gameplay_hud_update_game")
            hot, hot_said, hot_gen = through_the_lift(a.cc, tmp, "port-hot", L, s, supported=True, hot=(P, TICK))
        need(hot == expected(img, s, hooked=True), "the menus' update in a hot piece: the program printed\n%s\nwanted\n%s\n%s"
             % ("\n".join(hot), "\n".join(expected(img, s, hooked=True)), hot_said))
        piece = {f: n for n in os.listdir(hot_gen) if n.startswith("code_hot_") and n.endswith(".c")
                 for f in (P, TICK) if "void f_%08x(" % (BASE + f) in open(os.path.join(hot_gen, n), encoding="utf-8").read()}
        need(len(piece) == 2 and piece[P] != piece[TICK], "P and the menus' update are not in two hot pieces: %r" % piece)
        need(through == expected(img, s, hooked=True),
             "Longshot's hooks and the switches: the program printed (..., the menus' calls, the speed's calls)\n%s\nwanted\n%s\n%s"
             % ("\n".join(through), "\n".join(expected(img, s, hooked=True)), said))
        chunk = "".join(open(os.path.join(gen, n), encoding="utf-8").read() for n in sorted(os.listdir(gen)) if n.startswith("code_"))
        head = "void f_%08x(Ctx *__restrict A64_NOESC c) {\n" % (BASE + TICK)
        at = chunk.index(head) + len(head)
        tick = hooks.line(sites[0])
        need(chunk.startswith("{ extern uint8_t hos_patch_on[];", at) and chunk.index(tick, at) > chunk.index("\n", at),
             "the switch's line is not the first thing the menus' update does, before its hook: %r" % chunk[at:at + 300])
        need(switch_text(gen).count(tick) == 3, "the menus' hook is not in each of the three other versions")
        need(all(switch_text(gen).count(hooks.line(x)) == switch_text(gen).count("#define f_%08x " % (BASE + e))
                 for x, (_, e, _, _) in zip(sites[1:], PORT_SITES[1:])),
             "the speed's hooks are not in each version of their functions")
        # (review point 2: one version of a function a file, so a giant's versions are compiled side by side, each cut into
        # pieces as the chunks' are; the menus' update has three other versions: three files)
        need([os.path.basename(p) for p in sw.files(gen)] == [sw.FILE, "a64_switch_1.c", "a64_switch_2.c", "a64_switch_3.c"]
             and all(open(p, encoding="utf-8").read().count("#define f_%08x " % (BASE + TICK)) == 1 for p in sw.files(gen)[1:])
             and "#define " not in open(os.path.join(gen, sw.FILE), encoding="utf-8").read(),
             "the versions' files: %r" % [os.path.basename(p) for p in sw.files(gen)])
        # (a lift edited a second time: the lines come out, the edits find their places made, the lines go back in)
        import chunks
        before = {n: open(os.path.join(gen, n), encoding="utf-8").read() for n in os.listdir(gen) if n.endswith(".c")}
        with contextlib.redirect_stdout(io.StringIO()):
            chunks.edit_c(gen, collections.Counter(), True, whole=False, jobs=1)
        need(before == {n: open(os.path.join(gen, n), encoding="utf-8").read() for n in before}, "a second edit_c changes the files")

        # ---- finding 4: a hook entered with BL whose way back the build makes a RET. Alone it is a switch; with a mod that
        # is off writing over its routine's end, neither is one, and the hook is built as before the switch (Q not there)
        r_ips, q_ips = ips(MOD_R), ips(MOD_Q)
        files, L, img, s, log, got, d = case(a.cc, tmp, "r", {"01-r": r_ips})
        ret = [[CAVE3 + 4 + i, v] for i, v in enumerate(struct.pack("<I", RET))]
        need(files[0]["switch"] == 0 and all(w in files[0]["writes"] for w in ret) and got[6] == "P 0 0: 10 0 0 0"
             and got[6 + PER] == "P 1 0: 36 0 0 0", "a hook made a return, alone: %r %r" % (files[0], got))
        files, L, img, s, log, got, d = case(a.cc, tmp, "r-q", {"01-r": r_ips, "02-q": q_ips}, "on 01-r\noff 02-q\n")
        need([(f["mod"], f["switch"], f["kind"]) for f in files] == [("01-r", None, "code"), ("02-q", None, "off")]
             and all(w in files[0]["writes"] for w in ret) and not files[1]["writes"] and "taken by" not in files[0]["note"],
             "a mod that is off decides how a mod that is on is built: %r" % files)
        need(got[0] == "switches 0" and got[6] == "P 0 0: 36 0 0 0" and any("01-r: its switch takes a build" in x for x in log)
             and any("02-q: its switch takes a build" in x for x in log), "R with Q off: %r %r" % (got[:7], log))
        both, _ = collect(game_folder(tmp, "r-q-on", {"01-r": r_ips, "02-q": q_ips}))
        need([(f["switch"], f["kind"]) for f in both] == [(None, "code"), (None, "code")] and not all(w in both[0]["writes"] for w in ret),
             "R and Q both on: built as before the switch (Q's bytes over R's routine): %r" % both)

        # ---- finding 8: J2's jump resolves only with E on: the version with E off must not keep the lift's targets
        files, L, img, s, log, got, d = case(a.cc, tmp, "e", {"01-e": ips(MOD_E)})
        need(L.jt.get(BASE + J2 + 8) == [BASE + J2 + 12] and BASE + J2 in s.funcs, "E: J2's jump with E on: %r %r" % (L.jt, s.funcs))
        off_version = s.texts[fn(J2, 0)]
        need("switch (c->x[16])" not in off_version and "A64_IJUMP(c, c->x[16])" in off_version,
             "J2 with E off keeps the targets the lift found with E on:\n%s" % off_version)

        # ---- not switched: a mod at a place Longshot hooks; the switch for all, and for the mods that are on
        game = game_folder(tmp, "plan", {"01-a": a_ips, "02-b": b_ips}, "on 01-a\noff 02-b\n")
        main, lines = ep.Main(FakeMain()), []
        made = lambda: [dict(f, writes=[list(w) for w in f["writes"]]) for f in collect(game)[0]]
        files = made()
        need([(f["switch"], f["kind"], f["on"]) for f in files] == [(1, "code", True), (0, "code", False)], "the plan: %r" % files)
        files = made()
        planned = sw.plan(main, files, [(M + 4, 4)], log=lines.append)
        need(planned == ["01-a"] and [(f["switch"], f["kind"], f["writes"] != []) for f in files] == [(0, "code", True), (None, "off", False)]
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

        # ---- review of #1036: a mod that writes one of the game's import stubs (PLT: the lift takes it as a call of its target,
        # with no line of its own) and a mod with a code module (its start-up runs whatever the switch says) are no switches,
        # and a mod that is on says why in its files' note; a mod whose code is not accepted keeps its kind, on or off
        main = ep.Main(FakeMain())
        stub = 0x880
        for i, w in enumerate((0x90000010, 0xF9400211, 0x91000210, 0xD61F0220)):   # (adrp x16; ldr x17; add x16; br x17)
            struct.pack_into("<I", main.image, stub + 4 * i, w)
        entry = lambda mod, kind, on, writes, note="": {"mod": mod, "file": "p.ips", "hash": "0", "kind": kind, "note": note,
                                                         "on": on, "switch": None, "writes": [list(x) for x in writes]}
        files = [entry("plt", "code", True, [(stub + 8, 0x1F)]), entry("module", "code", True, [(F, 1)]),
                 entry("plain", "code", False, [(0x980, 1)]), entry("new", "unaccepted", False, [], "not accepted yet")]
        lines = []
        planned = sw.plan(main, files, [], log=lines.append, barred={"module": "it has a code module (exefs/subsdk0)"})
        need(planned == ["plain"] and [f["switch"] for f in files] == [None, None, 0, None]
             and "switched only by a build: it changes the game's import stub at main+%X" % stub in files[0]["note"]
             and "switched only by a build: it has a code module" in files[1]["note"] and files[3]["kind"] == "unaccepted"
             and files[3]["note"] == "not accepted yet" and any("plt: its switch takes a build" in x for x in lines),
             "a mod at an import stub, one with a module, one not accepted: %r %r" % (files, lines))
        # (through collect: a mod with a code module beside its patch file is no switch, on or off; not accepted, no switch at all)
        both, said = collect(game_folder(tmp, "module", {"01-a": a_ips, "02-b": b_ips}, "off 01-a\non 02-b\n", module=("01-a",)))
        need([(f["mod"], f["switch"], f["kind"]) for f in both] == [("01-a", None, "off"), ("02-b", 0, "code")]
             and any("01-a: its switch takes a build (it has a code module (exefs/subsdk0)" in x for x in said),
             "a mod with a code module: %r %r" % (both, said))
        game = game_folder(tmp, "unaccepted", {"01-a": a_ips, "02-b": b_ips}, "on 01-a\noff 02-b\n")
        with open(ep.trust_file(os.path.join(game, "mods.json")), encoding="utf-8") as f:
            trusted = json.load(f)
        trusted["mods"] = [e for e in trusted["mods"] if e["id"] != "local/02-b"]   # (02-b's acceptance taken away)
        with open(ep.trust_file(os.path.join(game, "mods.json")), "w", encoding="utf-8") as f:
            json.dump(trusted, f)
        both, _ = collect(game)
        need([(f["mod"], f["switch"], f["kind"]) for f in both] == [("01-a", 0, "code"), ("02-b", None, "unaccepted")]
             and not both[1]["writes"], "phase B's rule: a mod not accepted is switched or built in: %r" % both)
        files = [entry("made", "code", True, [(0x990 + o, b) for o, b in enumerate(struct.pack("<4I", 0x90000010, 0xF9400211,
                                                                                                0x91000210, 0xD61F0220))])]
        need(sw.plan(main, files, [], log=lines.append) == [] and files[0]["switch"] is None,
             "a mod that makes an import stub of its own is switched: %r" % files)

        # ---- finding 8: jump tables. A stand-in lifter whose one indirect jump takes its target from a byte of main
        # (in data: a switch that writes that byte, and one that writes another)
        sets, mem = sets_of([[(DATA, 3)], [(DATA + 8, 9)]])
        L2, img2, jump = stand_in(DATA, mem)
        need(sw.table_touch(L2, img2, sets, {}) == 1 and dict(sets.touch) == {jump: {0}},
             "a jump table in data a switch writes: %r" % dict(sets.touch))
        # (read through code a switch writes, by a switch that writes no data: the table check is for every switch)
        sets, mem = sets_of([[(0x940, 3)]])
        L2, img2, jump = stand_in(0x940, mem)
        need(sw.table_touch(L2, img2, sets, {}) == 1 and jump in sets.touch, "a jump table read through code a switch writes: %r" % dict(sets.touch))
        # (two switches write the table, the lower one over the higher one's byte: each alone changes a state)
        sets, mem = sets_of([[(DATA, 3)], [(DATA, 5)]])
        L2, img2, jump = stand_in(DATA, mem)
        need(sw.table_touch(L2, img2, sets, {}) == 1 and sets.touch[jump] == {0, 1}, "a jump table two switches write: %r" % dict(sets.touch))

        # ---- finding 9: an output-size place (nx2/oot_patches.py OUT_EDITS, which the supported build's whole lift must find
        # once each) that the function as written has not got and its version with a mod off has: the build goes on
        gen = os.path.join(tmp, "sizes")
        os.makedirs(gen)
        olds = [old for old, _ in oot_patches.OUT_EDITS]
        head = "void f_80001000(Ctx *__restrict A64_NOESC c) {\n"
        with open(os.path.join(gen, "code_000.c"), "w", newline="\n") as f:
            f.write('#include "a64.h"\nvoid f_80002000(Ctx *__restrict A64_NOESC c) {\n%s\nreturn;\n}\n%s    c->x[0] += 1ULL;\nreturn;\n}\n'
                    % ("\n".join(olds[:-1]), head))
        with open(os.path.join(gen, sw.FILE), "w", newline="\n") as f:
            f.write('#include "a64.h"\n%sf_80001000 { extern uint8_t hos_patch_on[]; const unsigned _s = hos_patch_on[0]; if (_s != 1u) '
                    '{ if (_s == 0u) { TAILCALL(f_80001000__s0); } } } */\n#define f_80001000 f_80001000__s0\n%s%s\nreturn;\n}\n'
                    '#undef f_80001000\n' % (sw.NOTE, head, olds[-1]))
        # (a second version, in its own file, without the place: the review's point that an edit one version has and another has
        # not goes unsaid. Now said, with the version's name)
        with open(os.path.join(gen, "a64_switch_2.c"), "w", newline="\n") as f:
            f.write('#include "a64.h"\n#define f_80001000 f_80001000__s1\n%s    c->x[0] += 2ULL;\nreturn;\n}\n#undef f_80001000\n' % head)
        with contextlib.redirect_stdout(io.StringIO()) as said:
            chunks.edit_c(gen, collections.Counter(), True, whole=True, jobs=1)   # (before: SystemExit, "found ... times")
        need("are only in a function's version with a mod switched off" in said.getvalue()
             and oot_patches.OUT_EDITS[-1][1] in open(os.path.join(gen, sw.FILE), encoding="utf-8").read(),
             "an output-size place only a version has: %s" % said.getvalue())
        need("f_80001000__s1: Longshot's edit output size place %d of %d (nx2/oot_patches.py) is not found in it"
             % (len(olds) - 1, len(olds)) in said.getvalue() and "f_80001000__s0: Longshot's edit" not in said.getvalue(),
             "an edit one version has and another has not is not said: %s" % said.getvalue())

        # ---- the review's point on #1576: the check that no patched function has locals reads the versions too
        import guest_locals
        gen = os.path.join(tmp, "locals")
        os.makedirs(gen)
        head = "void f_80003000(Ctx *__restrict A64_NOESC c) {\n"
        with open(os.path.join(gen, "code_000.c"), "w", newline="\n") as f:
            f.write('#include "a64.h"\n%s    c->x[0] += 1ULL;\nreturn;\n}\n' % head)
        with open(os.path.join(gen, sw.FILE), "w", newline="\n") as f:
            f.write('#include "a64.h"\n')
        with open(os.path.join(gen, "a64_switch_1.c"), "w", newline="\n") as f:
            f.write('#include "a64.h"\n#define f_80003000 f_80003000__s0\n%s    uint64_t x0_ = c->x[0];\n    hos_x(c);   /* %s) */\n'
                    'return;\n}\n#undef f_80003000\n' % (head, guest_locals.PATCH_MARK))
        try:
            guest_locals.check_patched(gen)
            stopped = ""
        except SystemExit as e:
            stopped = str(e)
        need("80003000" in stopped, "a version with a patch's mark and locals passes the check: %r" % stopped)
    print("PASS: ExeFS patches switched at a start: a mod's code built in on or off, each function it changes in a version a "
          "state, run in every state against an interpreter (a cave with a branch, a call and an adr; a function only the "
          "unpatched code calls; two mods on one function; a third built in for good or left out; the hot file and the "
          "compile's cut); Longshot's own edits once in every version; hooks' returns, jump tables, the plan and the key")


if __name__ == "__main__":
    main()
