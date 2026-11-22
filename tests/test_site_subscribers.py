"""Several subscribers a hook site, and vslot sites' thunks: host/game/sites.c as it is, game-free.

host/game/sites.c is compiled over a site list of this check's own (sites.def: an engine site, two plain sites, a vslot
site; sites_forms.h for them), a stand-in a64.h, and guest memory and host calls of its own (HOS_SITES_GUEST_PTR,
hos_hostcall), with a64_table.c's hos_vslot_resolved as the lift writes it for the vslot site. Then:

  - the engine's site alone keeps the engine's callback in its slot (one indirect call, as before subscribers);
  - listeners come after the owner, by their order (the services', then the mods' by load order), then by when they came;
    their answers are not the site's; with a listener the dispatcher is in the slot, and it answers the owner's answer;
  - one answerer: the first in order that asks; a later one that asks is not called, or with HOS_SITE_READ_IF_OUTRANKED
    called told it does not answer; the clash is told to the handler once a pair, naming both; the answerer gone, the next
    in order answers; the owner set by hos_site_set (a service) outranks the mods; hos_site_answerer names the answerer;
  - everyone gone: the flag off and the slot the none callback;
  - a vslot site: dormant, the game's vtable slot holds its method; subscribed, a host call's address the thunk is behind,
    which runs the callback and then the method (at = "entry"); unsubscribed, the method back; a slot holding anything else
    is never taken: the subscription is refused and the clash told;
  - one chain: a handler (hos_site_add) wraps the core, the owner and its subscribers, and answers from the core's answer;
    a handle is removed only by its own kind's call;
  - hos_site_form reads the table's form, thread and args.

python -I -B tests/test_site_subscribers.py [--cc gcc]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

A64_H = r'''#pragma once
#include <stdint.h>
#define A64_NOESC
typedef struct { uint64_t x[32]; uint64_t vreg[32][2]; } Ctx;
typedef void (*A64Fn)(Ctx *A64_NOESC);
A64Fn a64_lookup(uint64_t addr);
void *test_guest_ptr(uint64_t a);   /* (guest memory: this check's, HOS_SITES_GUEST_PTR) */
'''

SITES_DEF = r'''HOS_SITE_ENGINE(test_engine, "test.engine", test_engine_fn)
HOS_SITE(test_plain, "test.plain")
HOS_SITE(test_other, "test.other")
HOS_VSLOT(test_vslot, "test.vslot")
HOS_VALUE(test_value, "test.value", uint32_t, test_value_sym)
'''

FORMS_H = r'''HOS_SITE_FORM("test.engine", HOS_FORM_ENTRY, HOS_SITE_CAN_RETURN, "x0:ptr:thing")
HOS_SITE_FORM("test.other", HOS_FORM_REPLACE, 0, "")
HOS_SITE_FORM("test.plain", HOS_FORM_BRANCH, HOS_SITE_SERIAL, "x1:ptr:what w2:u32")
HOS_SITE_FORM("test.vslot", HOS_FORM_VSLOT_ENTRY, 0, "x0:ptr:self")
'''

MAIN = r'''
#include "sites.h"
#include "phases.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

volatile uint32_t test_value_sym;
int game_phase_add(GamePhase phase, int order, GamePhaseFn fn, void *user) { (void)phase, (void)order, (void)fn, (void)user; return 1; }

/* (the calls, in order) */
static char seen[256];
static void saw(const char *what) { strncat(seen, what, sizeof seen - strlen(seen) - 1); }

int test_engine_fn(Ctx *A64_NOESC c) { (void)c; saw("E"); return 5; }
static int service_fn(Ctx *A64_NOESC c) { (void)c; saw("S"); return 9; }
static int wrap(Ctx *A64_NOESC c) { saw("<"); int r = hos_site_next(c); saw(">"); return r + 1; }
static int sub(Ctx *A64_NOESC c, void *user, int site, int answers) {
    (void)c, (void)site;
    char one[8];
    snprintf(one, sizeof one, "%s%s", (const char *)user, answers ? "!" : "");
    saw(one);
    return ((const char *)user)[0];
}

/* (guest memory: the vtable's slot; a64_lookup: the method; host calls: one) */
static uint64_t vtable[8];
#define SLOT 0x84000028ull
#define METHOD 0x80001000ull
void *test_guest_ptr(uint64_t a) { return a >= 0x84000000ull && a < 0x84000000ull + sizeof vtable ? (char *)vtable + (a - 0x84000000ull) : NULL; }
static void method(Ctx *A64_NOESC c) { (void)c; saw("M"); }
A64Fn a64_lookup(uint64_t addr) { return addr == METHOD ? method : NULL; }
static void (*hostcall_fn)(Ctx *, void *);
uint64_t hos_hostcall(const char *name, void (*fn)(Ctx *c, void *user), void *user) {
    (void)user;
    CHECK(!strcmp(name, "test.vslot"));
    hostcall_fn = fn;
    return 0x06000000ull;
}
/* (a64_table.c, as nx2/hooks.py vslot_table_c writes it) */
const char *const *hos_vslot_resolved(const uint64_t **at);
const char *const *hos_vslot_resolved(const uint64_t **at) {
    static const char *const names[] = {"test.vslot", 0};
    static const uint64_t where[] = {SLOT, METHOD};
    *at = where;
    return names;
}

static char clash_seen[512];
static int nclash;
static void on_clash(int site, const char *holder, const char *refused) {
    char one[160];
    snprintf(one, sizeof one, "%s:%s>%s;", hos_site_name(site), holder, refused);
    strncat(clash_seen, one, sizeof clash_seen - strlen(clash_seen) - 1);
    nclash++;
}

static int hit(volatile uint8_t *on, HosSiteFn volatile *fn, Ctx *c) {
    seen[0] = 0;
    return *on ? (*fn)(c) : -1;
}

int main(void) {
    Ctx c;
    memset(&c, 0, sizeof c);
    hos_site_clash_handler(on_clash);
    const int eng = hos_site_index("test.engine"), plain = hos_site_index("test.plain"), vs = hos_site_index("test.vslot");
    CHECK(eng == 0 && plain == 1 && vs == 3 && hos_site_count() == 4);

    /* the engine alone: its callback in the slot */
    CHECK(hos_site_on_test_engine == 1 && hos_site_fn_test_engine == test_engine_fn);

    /* listeners after the owner, by order then by when they came; the owner's answer stands */
    const int l_mod1 = hos_site_subscribe(eng, HOS_SITE_ORDER_MOD + 1, "mod/one", 0, sub, "b");
    const int l_svc = hos_site_subscribe(eng, HOS_SITE_ORDER_SERVICE + 3, "items", 0, sub, "a");
    const int l_mod0 = hos_site_subscribe(eng, HOS_SITE_ORDER_MOD + 0, "mod/zero", 0, sub, "c");
    const int l_mod1b = hos_site_subscribe(eng, HOS_SITE_ORDER_MOD + 1, "mod/one", 0, sub, "d");
    CHECK(l_mod1 > 0 && l_svc > 0 && l_mod0 > 0 && l_mod1b > 0);
    CHECK(hos_site_fn_test_engine != test_engine_fn);
    CHECK(hit(&hos_site_on_test_engine, &hos_site_fn_test_engine, &c) == 5);
    CHECK(!strcmp(seen, "Eacbd"));
    char who[64];
    CHECK(hos_site_answerer(eng, who, sizeof who) && !strcmp(who, "engine"));
    CHECK(nclash == 0);   /* (listeners ask nothing) */
    CHECK(hos_site_unsubscribe(l_mod1) && hos_site_unsubscribe(l_svc) && hos_site_unsubscribe(l_mod0) && hos_site_unsubscribe(l_mod1b));
    CHECK(!hos_site_unsubscribe(l_mod1));
    CHECK(hos_site_fn_test_engine == test_engine_fn);   /* (alone again: the plain callback back in the slot) */

    /* one chain: a handler (hos_site_add) wraps the core, the owner and its subscribers; the core's answer is the owner's */
    const int l_in = hos_site_subscribe(eng, HOS_SITE_ORDER_MOD, "mod/in", 0, sub, "l");
    const int w_out = hos_site_add("test.engine", wrap, 0);
    CHECK(l_in > 0 && w_out > 0 && l_in != w_out);
    CHECK(hit(&hos_site_on_test_engine, &hos_site_fn_test_engine, &c) == 6 && !strcmp(seen, "<El>"));
    CHECK(!hos_site_unsubscribe(w_out) && !hos_site_remove(l_in));   /* (each removes only its own kind) */
    CHECK(hos_site_remove(w_out) && hos_site_unsubscribe(l_in));
    CHECK(hos_site_fn_test_engine == test_engine_fn);

    /* one answerer at a site with no owner: the first in order that asks */
    CHECK(hos_site_on_test_plain == 0 && hos_site_fn_test_plain == hos_site_none);
    const int a1 = hos_site_subscribe(plain, HOS_SITE_ORDER_MOD + 2, "mod/late", HOS_SITE_ANSWER, sub, "y");
    CHECK(a1 > 0);
    CHECK(hit(&hos_site_on_test_plain, &hos_site_fn_test_plain, &c) == 'y' && !strcmp(seen, "y!"));
    const int a0 = hos_site_subscribe(plain, HOS_SITE_ORDER_MOD + 1, "mod/early", HOS_SITE_ANSWER, sub, "x");
    const int r0 = hos_site_subscribe(plain, HOS_SITE_ORDER_MOD + 3, "mod/reader", HOS_SITE_ANSWER | HOS_SITE_READ_IF_OUTRANKED,
                                      sub, "z");
    CHECK(a0 > 0 && r0 > 0);
    CHECK(hit(&hos_site_on_test_plain, &hos_site_fn_test_plain, &c) == 'x');
    CHECK(!strcmp(seen, "x!z"));   /* (mod/late outranked and not called; mod/reader called to read) */
    CHECK(strstr(clash_seen, "test.plain:mod/early>mod/late;") && strstr(clash_seen, "test.plain:mod/early>mod/reader;"));
    const int before = nclash;
    hos_site_subscribe(plain, HOS_SITE_ORDER_MOD + 9, "mod/listener", 0, sub, "w");   /* (a rebuild: no clash told twice) */
    CHECK(nclash == before);
    CHECK(hos_site_answerer(plain, who, sizeof who) && !strcmp(who, "mod/early"));
    CHECK(hos_site_unsubscribe(a0));   /* (the answerer gone: the next in order answers) */
    CHECK(hit(&hos_site_on_test_plain, &hos_site_fn_test_plain, &c) == 'y' && !strcmp(seen, "y!zw"));
    /* a service's owner (hos_site_set) outranks the mods */
    CHECK(hos_site_set("test.plain", service_fn));
    CHECK(hit(&hos_site_on_test_plain, &hos_site_fn_test_plain, &c) == 9 && !strcmp(seen, "Szw"));
    CHECK(strstr(clash_seen, "test.plain:engine>mod/late;") != NULL);
    CHECK(hos_site_get("test.plain") == service_fn);
    CHECK(hos_site_set("test.plain", NULL));
    CHECK(hit(&hos_site_on_test_plain, &hos_site_fn_test_plain, &c) == 'y');
    /* everyone gone */
    for (int h = 1; h < 64; h++) hos_site_unsubscribe(h);
    CHECK(hos_site_on_test_plain == 0 && hos_site_fn_test_plain == hos_site_none && !hos_site_answerer(plain, who, sizeof who));
    CHECK(hos_site_on_test_engine == 1 && hos_site_fn_test_engine == test_engine_fn);

    /* a vslot site: dormant, the method in the game's slot */
    vtable[5] = METHOD;
    uint64_t slot = 0, m = 0;
    CHECK(hos_vslot_where(vs, &slot, &m) && slot == SLOT && m == METHOD);
    CHECK(hos_site_on_test_vslot == 0 && vtable[5] == METHOD);
    const int v1 = hos_site_subscribe(vs, HOS_SITE_ORDER_MOD, "mod/v", 0, sub, "v");
    CHECK(v1 > 0 && vtable[5] == 0x06000000ull && hostcall_fn != NULL);
    seen[0] = 0;
    if (hostcall_fn) hostcall_fn(&c, NULL);   /* (a virtual call through the slot: a64_lookup finds the host call) */
    CHECK(!strcmp(seen, "vM"));   /* (the callback, then the method) */
    CHECK(hos_site_unsubscribe(v1) && vtable[5] == METHOD && hos_site_on_test_vslot == 0);
    vtable[5] = METHOD + 0x100;   /* (the slot holds something else: never taken) */
    CHECK(hos_site_subscribe(vs, HOS_SITE_ORDER_MOD, "mod/v", 0, sub, "v") == 0 && vtable[5] == METHOD + 0x100);
    CHECK(hos_site_on_test_vslot == 0 && strstr(clash_seen, "test.vslot:") != NULL);

    /* the forms */
    HosSiteForm f;
    CHECK(hos_site_form(plain, &f) && f.form == HOS_FORM_BRANCH && f.serial && f.reads_answer && !strcmp(f.args, "x1:ptr:what w2:u32"));
    CHECK(hos_site_form(eng, &f) && f.form == HOS_FORM_ENTRY && !f.serial && f.reads_answer);
    CHECK(hos_site_form(hos_site_index("test.other"), &f) && f.form == HOS_FORM_REPLACE && !f.reads_answer);
    CHECK(!hos_site_form(99, &f));

    printf(fails ? "site_subscribers: %d FAILED\n" : "site_subscribers: all passed\n", fails);
    return fails != 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "cc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="longshot-site-subs-") as tmp:
        tmp = Path(tmp)
        for name in ("sites.c", "sites.h", "phases.h"):
            shutil.copy(ROOT / "host" / "game" / name, tmp / name)
        (tmp / "a64.h").write_text(A64_H, encoding="utf-8")
        (tmp / "sites.def").write_text(SITES_DEF, encoding="utf-8")
        (tmp / "sites_forms.h").write_text(FORMS_H, encoding="utf-8")
        (tmp / "main.c").write_text(MAIN, encoding="utf-8")
        exe = tmp / "subs.exe"
        build = subprocess.run([a.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-O1", "-I", str(tmp),
                                "-DHOS_SITES_GUEST_PTR(a)=test_guest_ptr(a)", "-include", str(tmp / "a64.h"),
                                str(tmp / "main.c"), str(tmp / "sites.c"), "-o", str(exe)],
                               text=True, capture_output=True)
        if build.returncode:
            raise SystemExit("FAIL: the check does not build:\n" + build.stderr)
        run = subprocess.run([str(exe)], text=True, capture_output=True, timeout=60)
        print(run.stdout, end="")
        if run.returncode or "all passed" not in run.stdout:
            raise SystemExit("FAIL: " + run.stderr)
    print("PASS: several subscribers a site in a defined order with one answerer, clashes named, and vslot thunks")


if __name__ == "__main__":
    main()
