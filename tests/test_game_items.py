"""The item service (host/game/items.c) and the `items` namespace's host side (host/modapi/items.c), without a game.

tests/game_items_test.c builds a GameDataMgr of its own (a Bool container holding songs' IsGet flags, a Bool64bitKey
container of placements) in bounded windows of guest memory, compiled with items.c and flags.c as they are and a hos.h and
sites.h of this check's: the reason names and item names; the scan of the placements alone (a check for each 0 to 1, a
reset place apart, a load told by a lasting flag back to 0, another container, another count, another id, or too many at
once); nothing watched or told before game_items_watch(1) and after game_items_watch(0) (parity gate 5); checks with
their map; the pouch's adds as the two sites see them (one not added, one inside another, a count of 0, more than the
frame keeps); songs learned and given by their flags, once, and taken (their flag back to 0 is no load); the pouch's add through OneShotAddOrRemovePouchContent with
its reason, its tag reported back, a refusal, a pouch not ready, a thread that is not the game's; a pouch content taken with a negative
count, down to none and reported to no one; and when an item can be given.

tests/modapi_items_test.c runs host/modapi/items.c with a scripted item service: the grants' file read back (an escaped
key, a grant given and not saved, a line that is no grant, another mod's key), grants queued, known and refused, one given
a frame to a running mod that holds items.grant and only when the game can take one, a load putting what was given back in
the queue, a save keeping the keyed grants and dropping the others, a grant the game refuses, the events' payloads (the
mod and key of a mod's grant, none for the game's own, an unknown reason, `map/id`), held, and remove (at the call,
only when the game can take one, its count's range, a refusal, nothing queued).

Then, in the source: the sites are in the table with a host line each, the item service's addresses are in host/game/
only (the Debug tab's pouch calls go through it), and the save requests reach it.

python -I -B tests/test_game_items.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block   # noqa: E402

HOS_H = r'''#pragma once
#include <stdint.h>
#include <string.h>
typedef struct GuestContext { uint64_t x[32]; } Ctx;
#define A64_NOESC
#define SLOTS 0x84c00000ull
#define HEAP 0x10000000ull
extern unsigned char slots[0x400000], heap[0x100000];
extern int self_is_guest;
extern Ctx self_ctx;
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= SLOTS && n <= sizeof slots && a - SLOTS <= sizeof slots - n) return slots + (a - SLOTS);
    if (a >= HEAP && n <= sizeof heap && a - HEAP <= sizeof heap - n) return heap + (a - HEAP);
    return (void *)0;
}
#define HOS_WRITTEN(p, n) ((void)(p), (void)(n))
#define A64_PTR(a) hos_guest_range((a), 1)
static inline int hos_game_is_mkw(void) { return 0; }
static inline int hos_self(void) { return self_is_guest; }
static inline Ctx *hos_ctx(void) { return &self_ctx; }
void hos_log(const char *fmt, ...);
static inline uint64_t recomp_load64(Ctx *c, uint64_t a) { uint64_t v = 0; void *p = hos_guest_range(a, 8); (void)c; if (p) memcpy(&v, p, 8); return v; }
static inline uint32_t recomp_load32(Ctx *c, uint64_t a) { uint32_t v = 0; void *p = hos_guest_range(a, 4); (void)c; if (p) memcpy(&v, p, 4); return v; }
static inline void recomp_store64_sp(Ctx *c, uint64_t a, uint64_t v) { void *p = hos_guest_range(a, 8); (void)c; if (p) memcpy(p, &v, 8); }
static inline void recomp_store32_sp(Ctx *c, uint64_t a, uint32_t v) { void *p = hos_guest_range(a, 4); (void)c; if (p) memcpy(p, &v, 4); }
'''

SITES_H = r'''#pragma once
#include "../hos.h"
typedef int (*HosSiteFn)(Ctx *A64_NOESC c);
int hos_site_set(const char *name, HosSiteFn fn);
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    sites = (ROOT / "host/game/sites/e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348/sites.toml").read_text(encoding="utf-8")
    sdef = (ROOT / "host/game/sites.def").read_text(encoding="utf-8")
    for name, ident in (("items.pouchAdd", "items_pouchAdd"), ("items.pouchAdded", "items_pouchAdded"), ("save.load", "save_load")):
        check('name = "%s"' % name in sites, "host/game/sites/<build>/sites.toml has no site %s" % name)
        check('HOS_SITE(%s, "%s")' % (ident, name) in sdef, "host/game/sites.def has no line for %s" % name)
    # (the table parses, and each new site is the form the service's callbacks expect)
    sys.path.insert(0, str(ROOT / "nx2"))
    import hooks
    table = {s.name: s for s in hooks.load("e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348")}
    check(table["items.pouchAdd"].at == "entry" and table["items.pouchAdded"].at == "return", "the pouch's sites: entry and return")
    check(table["items.pouchAdd"].function == table["items.pouchAdded"].function == "f_8112d570", "both sites on the pouch's add")
    check(table["save.load"].at == "before" and table["save.load"].thread == "worker", "save.load: before, on a worker")
    # the Debug tab's pouch calls go through the service; its addresses are host/game/'s only
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    for address in ("0x828d4a70", "0x805b63e0", "0x84c9e0d0", "0x84e98e28", "0x83f0a6d8"):
        check(address not in main.lower(), "host/hos_main.c keeps the item service's address %s" % address)
    check("game_items_pouch_change(c, name, delta)" in block(main, "static int oot_pouch_change("),
          "oot_pouch_change does not go through the item service")
    check("game_items_note_save();" in block(main, "int hos_oot_trace_save(Ctx *c) {"),
          "the save requests do not reach the item service")
    loader = (ROOT / "host/modapi/loader.c").read_text(encoding="utf-8")
    update = block(loader, "static void on_update(")
    check(update.index("lsapi_fire_game_update") < update.index("modrt_items_frame()") < update.index("modrt_frame_end"),
          "the item events are not fired after update, inside the frame's budget")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory(prefix="game-items-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(HOS_H, encoding="utf-8")
        (tmp / "game" / "sites.h").write_text(SITES_H, encoding="utf-8")
        for name in ("flags.c", "flags.h", "game.h", "items.c", "items.h", "state.h"):
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("game_items_test.exe" if os.name == "nt" else "game_items_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_items_test.c"), str(tmp / "game" / "flags.c"), str(tmp / "game" / "items.c"),
                        "-o", str(exe), "-lm"], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "game_items_test: %s%s" % (r.stdout, r.stderr))

        # host/modapi/items.c, with the posix layer as the game's Linux build has it (its atomic write's rename)
        shim = tmp / "win32_posix.o"
        flags = ["-std=gnu11", "-O1", "-g", "-D_GNU_SOURCE", "-DQUICKJS_NG_BUILD", "-I", str(ROOT / "host/posix"),
                 "-I", str(ROOT / "host"), "-I", str(ROOT / "host/modapi"), "-I", str(ROOT / "third_party/quickjs-ng")]
        if os.name != "nt":
            subprocess.run([a.cc, "-std=gnu11", "-O1", "-w", "-I", str(ROOT / "host/posix"), "-c",
                            str(ROOT / "host/posix/win32_posix.c"), "-o", str(shim)], check=True)
        exe2 = tmp / ("modapi_items_test.exe" if os.name == "nt" else "modapi_items_test")
        subprocess.run([a.cc] + flags + ["-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "modapi_items_test.c"),
                                         str(ROOT / "host" / "modapi" / "items.c")] +
                       ([str(shim), "-lpthread", "-ldl", "-lm"] if os.name != "nt" else []) + ["-o", str(exe2)], check=True)
        user = tmp / "user folder é"
        user.mkdir()
        r = subprocess.run([str(exe2), str(user)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "modapi_items_test: %s%s" % (r.stdout, r.stderr))
    print("PASS: the item service and the items namespace's host side")


if __name__ == "__main__":
    main()
