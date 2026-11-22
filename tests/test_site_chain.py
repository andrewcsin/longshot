"""Several handlers on one hook site (host/game/sites.c hos_site_add, hos_site_remove, hos_site_next; host/game/sites.h,
docs/dev/reference/hooks.md#several-handlers-on-one-site), game-free: host/game/sites.c compiled with a stand-in site list
and run.

  - a site with no handler added is as before: its own callback in the slot, called straight from the hook (an engine
    site on from the start, a run-time one off), so the dormant cost and a lone callback's are unchanged;
  - handlers run lowest priority first, the earlier added first among equals, the site's own callback last; each runs the
    rest with hos_site_next and returns the answer it wants, so wrapping a call or a return value and an allow site's
    condition compose where one replacement would shut the others out;
  - a handler that does not call hos_site_next stops the chain; hos_site_next outside a handler answers 0;
  - a hook reached inside a handler's call runs its own site's chain, and the first chain then goes on where it was;
  - removing every handler puts the site's own callback back in the slot itself; a removed handle, or one never given,
    removes nothing; a site takes HOS_SITE_HANDLERS handlers, the next is refused;
  - hos_site_set still sets the site's own callback, under its handlers;
  - and the real site list (host/game/sites.def) compiles with it, warnings as errors.

python -I -B tests/test_site_chain.py [--cc gcc]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "host" / "game"
A64_H = """#include <stdint.h>
#define A64_NOESC
typedef struct { uint64_t x[32]; } Ctx;
typedef void (*A64Fn)(Ctx *A64_NOESC);
A64Fn a64_lookup(uint64_t guest);
#define A64_PTR(a) ((void *)(uintptr_t)(a))
"""

SITES_DEF = '''HOS_SITE_ENGINE(test_engine, "test.engine", engine_fn)
HOS_SITE(test_plain, "test.plain")
HOS_SITE_ENGINE(test_inner, "test.inner", inner_fn)
'''

TEST = r'''
#include <stdio.h>
#include <string.h>
#include "sites.h"
#include "phases.h"

int game_phase_add(GamePhase phase, int order, GamePhaseFn fn, void *user) { (void)phase, (void)order, (void)fn, (void)user; return 1; }
/* (the vslot sites' needs: none here, a stand-in list with no HOS_VSLOT line) */
A64Fn a64_lookup(uint64_t guest) { (void)guest; return 0; }
uint64_t hos_hostcall(const char *name, void (*fn)(Ctx *c, void *user), void *user) { (void)name, (void)fn, (void)user; return 0; }

static char trail[256];
static void mark(const char *s) { strncat(trail, s, sizeof trail - strlen(trail) - 1); }
static int fails;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL: %s\n", what); fails++; } } while (0)

/* (what the lifted hook does at the site: nx2/hooks.py line()) */
static int hook(volatile uint8_t *on, HosSiteFn volatile *fn, Ctx *c) { return *on ? (*fn)(c) : -1; }
#define HOOK(id, c) hook(&hos_site_on_##id, &hos_site_fn_##id, c)

int engine_fn(Ctx *c) { (void)c; mark("E"); return 7; }
int inner_fn(Ctx *c) { (void)c; mark("I"); return 3; }
static int wrap_a(Ctx *c) { mark("a<"); int r = hos_site_next(c); mark(">a"); return r + 100; }
static int wrap_b(Ctx *c) { mark("b<"); int r = hos_site_next(c); mark(">b"); return r * 2; }
static int wrap_c(Ctx *c) { mark("c<"); int r = hos_site_next(c); mark(">c"); return r; }
static int stop(Ctx *c) { (void)c; mark("S"); return 42; }
static int veto(Ctx *c) { mark("v"); return c->x[0] && hos_site_next(c); }   /* (an allow site's condition) */
static int nested(Ctx *c) {   /* (a hook reached while this handler runs: its own chain, then this one goes on) */
    mark("n<"); int inner = HOOK(test_inner, c); mark("|"); int r = hos_site_next(c); mark(">n"); return r + inner;
}
static int note(Ctx *c) { mark("i"); return hos_site_next(c) + 1000; }

int main(void) {
    Ctx ctx; memset(&ctx, 0, sizeof ctx); Ctx *c = &ctx;
    /* no handler: as before */
    CHECK(hos_site_fn_test_engine == engine_fn && hos_site_on_test_engine == 1, "an engine site's slot is its callback");
    CHECK(hos_site_on_test_plain == 0 && hos_site_fn_test_plain == hos_site_none, "a run-time site starts off");
    CHECK(HOOK(test_plain, c) == -1, "an off site calls nothing");
    CHECK(hos_site_next(c) == 0, "hos_site_next outside a handler answers 0");
    /* order: priority, then the order added; the site's own callback last */
    int ha = hos_site_add("test.engine", wrap_a, 10), hb = hos_site_add("test.engine", wrap_b, 0);
    int hc = hos_site_add("test.engine", wrap_c, 0);
    CHECK(ha > 0 && hb > 0 && hc > 0 && ha != hb && hb != hc, "handles");
    CHECK(hos_site_fn_test_engine != engine_fn && hos_site_on_test_engine == 1, "with handlers the slot is the dispatcher");
    trail[0] = 0;
    int r = HOOK(test_engine, c);
    CHECK(!strcmp(trail, "b<c<a<E>a>c>b"), trail);
    CHECK(r == (7 + 100) * 2, "each handler's answer from the rest's");
    /* a handler that does not call the rest stops the chain */
    int hs = hos_site_add("test.engine", stop, 5);
    trail[0] = 0;
    r = HOOK(test_engine, c);
    CHECK(!strcmp(trail, "b<c<S>c>b") && r == 84, trail);
    CHECK(hos_site_remove(hs) == 1 && hos_site_remove(hs) == 0 && hos_site_remove(9999) == 0 && hos_site_remove(0) == 0,
          "remove: once, and nothing for a handle not given");
    /* nested: a hook inside a handler's call */
    int hn = hos_site_add("test.engine", nested, -5), hi = hos_site_add("test.inner", note, 0);
    trail[0] = 0;
    r = HOOK(test_engine, c);
    CHECK(!strcmp(trail, "n<iI|b<c<a<E>a>c>b>n"), trail);
    CHECK(r == (7 + 100) * 2 + 1003, "the nested chain's answer, then the outer one's");
    CHECK(hos_site_remove(hn) && hos_site_remove(hi) && hos_site_remove(ha) && hos_site_remove(hb) && hos_site_remove(hc),
          "remove each");
    CHECK(hos_site_fn_test_engine == engine_fn && hos_site_on_test_engine == 1, "no handler left: the callback itself again");
    CHECK(hos_site_fn_test_inner == inner_fn, "the inner site's callback itself again");
    /* a run-time site with handlers only: on while they are there */
    int hv = hos_site_add("test.plain", veto, 0);
    CHECK(hos_site_on_test_plain == 1, "a handler turns a run-time site on");
    c->x[0] = 1; trail[0] = 0;
    CHECK(HOOK(test_plain, c) == 0 && !strcmp(trail, "v"), "the end of a chain with no callback of the site's answers 0");
    hos_site_set("test.plain", inner_fn);
    c->x[0] = 1; trail[0] = 0;
    CHECK(HOOK(test_plain, c) == 1 && !strcmp(trail, "vI"), "hos_site_set's callback under the handlers");
    c->x[0] = 0; trail[0] = 0;
    CHECK(HOOK(test_plain, c) == 0 && !strcmp(trail, "v"), "a condition that says no: the rest not run");
    hos_site_set("test.plain", NULL);
    CHECK(hos_site_on_test_plain == 1, "the handler keeps the site on without a callback of its own");
    CHECK(hos_site_remove(hv) && hos_site_on_test_plain == 0 && hos_site_fn_test_plain == hos_site_none,
          "the last handler gone: off, the slot calling nothing");
    /* capacity, unknown sites */
    int h[HOS_SITE_HANDLERS + 1];
    for (int i = 0; i < HOS_SITE_HANDLERS; i++) h[i] = hos_site_add("test.plain", wrap_c, i);
    CHECK(h[HOS_SITE_HANDLERS - 1] > 0 && hos_site_add("test.plain", wrap_c, 0) == 0, "a site takes HOS_SITE_HANDLERS handlers");
    for (int i = 0; i < HOS_SITE_HANDLERS; i++) hos_site_remove(h[i]);
    CHECK(hos_site_add("test.none", wrap_c, 0) == 0 && hos_site_add("test.plain", NULL, 0) == 0, "no such site, no handler");
    CHECK(hos_site_on_test_plain == 0, "off again");
    if (!fails) printf("all passed\n");
    return fails != 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=shutil.which("gcc") or shutil.which("clang") or "cc")
    a = p.parse_args()
    flags = ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1"]
    with tempfile.TemporaryDirectory(prefix="site-chain-") as d:
        tmp = Path(d)
        stand = tmp / "stand"   # (a64.h's stand-in: the lifted code's own headers exist only after a lift)
        stand.mkdir()
        (stand / "a64.h").write_text(A64_H, encoding="utf-8")
        flags += ["-I", str(stand)]
        # (the real list: every site of host/game/sites.def, its engine callbacks declared by sites.h)
        real = subprocess.run([a.cc, *flags, "-fsyntax-only", "-I", str(GAME), str(GAME / "sites.c")], text=True,
                              capture_output=True)
        if real.returncode:
            raise SystemExit("FAIL: host/game/sites.c does not compile with host/game/sites.def:\n" + real.stderr)
        for f in ("sites.c", "sites.h", "phases.h", "sites_forms.h"):
            shutil.copy(GAME / f, tmp / f)
        (tmp / "sites.def").write_text(SITES_DEF, encoding="utf-8")
        (tmp / "test.c").write_text(TEST, encoding="utf-8")
        binary = tmp / "chain"
        build = subprocess.run([a.cc, *flags, "-I", str(tmp), str(tmp / "sites.c"), str(tmp / "test.c"), "-o", str(binary)],
                               text=True, capture_output=True)
        if build.returncode:
            raise SystemExit("FAIL: the stand-in build:\n" + build.stderr)
        run = subprocess.run([str(binary)], text=True, capture_output=True, timeout=30)
        sys.stdout.write(run.stdout)
        if run.returncode or "all passed" not in run.stdout:
            raise SystemExit("FAIL: host/game/sites.c's handler chains (above)")
    print("test_site_chain: ok")


if __name__ == "__main__":
    main()
