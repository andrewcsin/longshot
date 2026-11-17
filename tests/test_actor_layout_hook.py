"""The actor filter's hook in the game's layout reader (nx2/oot_patches.py patch_actor_layout) and its glue (host/oot_actors.c), game-free.

The patch: the layout reader (f_80c1ba50) is given a call at its head, and its one call of the actor registry (f_83b072b0, at its return
address 0x80c1beac) goes through the host with the game's function, in text shaped as the lift writes it, through patch_file as a lift does;
the registry's other callers are left, a second run changes nothing, another build and a drifted anchor are left alone (never half a patch),
and the lift's report warns when the hook was not found once.

The glue is compiled as it is, with a made-up guest memory holding a layout file built from invented actors (tests/test_actor_ties.py) and a
model of the layout reader's loop around the patched call: the entry's name, its hash and the file's place in the frame the way the
lifted reader keeps them. Then:
- no rule: every entry is registered, and the log says what was read;
- a rule leaves out the entries of a family that nothing ties, keeps the tied ones (an event links to one, a door to another), and with force
  leaves them out too; a kind that is never offered is registered whatever the rule says;
- a left-out entry gets what the game's registry answers for a kind it cannot make, 0 and the id 0xffffffff, and the game's function is not called;
- the menu's switches wait while the Debug tools are off; the environment's and the command's rules do not;
- an entry whose hash and kind are not the file's, a file that cannot be read, a layout the hook did not see begun: nothing is left out;
- a second load of an area counts afresh, the Dynamic layout after the Static one adds to it;
- the page's rows, the list command, the reload command and the summary line a second after a load.

    python -I -B tests/test_actor_layout_hook.py [--cc gcc]
"""
import argparse
import collections
import io
import shutil
import subprocess
import sys
import tempfile
from contextlib import redirect_stdout
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(ROOT / "tests"))
import oot_patches  # noqa: E402
import test_actor_ties as T  # noqa: E402

HEAD = "void f_80c1ba50(Ctx *__restrict A64_NOESC c) {\n"
CALL = "c->x[30] = 0x80c1beacULL; f_83b072b0(c);"

# the layout reader's loop, reduced to what the hook reads: the lifted text around the call is the lift's own; the rest is the model
LIFTED = r'''#include "a64.h"
void f_83b072b0(Ctx *A64_NOESC);
void model_prepare(Ctx *c, int i);
void model_after(Ctx *c, int i);
extern int model_entries;
void f_80c1ba50(Ctx *__restrict A64_NOESC c) {
    /* nop/hint */
    { uint64_t _r = ((uint64_t)0 | ((c->x[0]) << 0)); c->x[20] = _r; }
    for (int i = 0; i < model_entries; i++) {
        model_prepare(c, i);
        { uint64_t _r = ((uint64_t)0 | ((c->x[0]) << 0)); c->x[0] = _r; }
c->x[30] = 0x80c1beacULL; f_83b072b0(c);
        model_after(c, i);
    }
}
void f_83af4380(Ctx *__restrict A64_NOESC c) {
    c->x[1] = 0xffffffffULL;
c->x[30] = 0x83af43f8ULL; f_83b072b0(c);
if (c->x[0] == 0) { goto L_83af442c; }
L_83af442c:;
}
'''


def patch_text():
    out, counts, lines = oot_patches.patch_file(LIFTED, "code_009.c", True)
    return out, counts, lines


STUBS = {
    "a64.h": r'''#pragma once
#include <stdint.h>
#include <string.h>
#define A64_NOESC
typedef struct { uint64_t x[32]; uint8_t n, z, c, v; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define GUEST 0x80000000ull
#define MEM_SIZE 0x100000
extern unsigned char mem[MEM_SIZE];
static inline uint64_t recomp_load8(Ctx *c, uint64_t a) { (void)c; return mem[a - GUEST]; }
static inline uint64_t recomp_load32(Ctx *c, uint64_t a) { uint32_t v; (void)c; memcpy(&v, mem + (a - GUEST), 4); return v; }
static inline uint64_t recomp_load64(Ctx *c, uint64_t a) { uint64_t v; (void)c; memcpy(&v, mem + (a - GUEST), 8); return v; }
static inline void recomp_store32(Ctx *c, uint64_t a, uint64_t v) { uint32_t w = (uint32_t)v; (void)c; memcpy(mem + (a - GUEST), &w, 4); }
static inline void recomp_store64(Ctx *c, uint64_t a, uint64_t v) { (void)c; memcpy(mem + (a - GUEST), &v, 8); }
''',
    "hos.h": r'''#pragma once
#include "a64.h"
#include <stddef.h>
static inline void *hos_guest_range(uint64_t a, uint64_t n) { return a >= GUEST && n <= MEM_SIZE && a - GUEST <= MEM_SIZE - n ? mem + (a - GUEST) : (void *)0; }
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
''',
    "windows.h": r'''#pragma once
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static inline void AcquireSRWLockExclusive(SRWLOCK *l) { (*l)++; }
static inline void ReleaseSRWLockExclusive(SRWLOCK *l) { (*l)--; }
static inline void AcquireSRWLockShared(SRWLOCK *l) { (*l)++; }
static inline void ReleaseSRWLockShared(SRWLOCK *l) { (*l)--; }
''',
}

FIXTURE = r'''#include "hos.h"
#include "../gpu/vk/vk_api.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
unsigned char mem[MEM_SIZE];

/* the game's side: logs, clock, the area, the Debug tools, the reload */
static char logbuf[1 << 16];
void hos_log(const char *fmt, ...) { va_list a; size_t n = strlen(logbuf); va_start(a, fmt); vsnprintf(logbuf + n, sizeof logbuf - n, fmt, a); va_end(a); strcat(logbuf, "\n"); }
static int64_t clock_ns = 1000;
int64_t hos_now_ns(void) { return clock_ns; }
static const char *area = "Market_Child";
static int debug_on = 1, reload_ok = 1, reloads;
int rx_option(int id, int otherwise) { return id == HOS_OPT_CHEAT_ACTORS ? debug_on : otherwise; }
int hos_oot_current_map(char *out, size_t cap) { if (!area[0]) return 0; snprintf(out, cap, "%s", area); return 1; }
int hos_oot_reload_area(void) { reloads++; return reload_ok; }

/* the glue under test */
void hos_oot_actors_layout(Ctx *c);
void hos_oot_actor_add(Ctx *c, A64Fn game);
void hos_oot_actors_tick(int64_t now);
int hos_oot_actors_list(MkwVkActorRow *rows, int max, char *area_out, int cap, int32_t *never);
void hos_oot_actors_set(const char *family, int off);
int hos_oot_actors_command(const char *line);

/* the layout reader's frame: the file's place at x29-88, the entry's name at the pointer at x29-8, its hash at sp+200, the id at x29-32 */
#define FILE_AT (GUEST + 0x1000)
#define NAMES_AT (GUEST + 0x40000)
#define SP (GUEST + 0x70000)
#define FP (GUEST + 0x80000)
int model_entries;
static struct { const char *kind; uint64_t hash; } entry[16];
static uint64_t shown_hash_shift;       /* (a test: the hash is read at the wrong place) */
static int game_calls, instances[16];
static unsigned out_ids[16];
void f_83b072b0(Ctx *c) {   /* the game's registry: an instance and an id */
    game_calls++;
    recomp_store32(c, c->x[4], 0x100 + (uint32_t)game_calls);
    c->x[0] = 0x84000000ull + (uint64_t)game_calls;
    c->x[1] = c->x[2] = c->x[8] = 0xdead;
}
void model_prepare(Ctx *c, int i) {
    memcpy(mem + (NAMES_AT - GUEST) + 64 * i, entry[i].kind, strlen(entry[i].kind) + 1);
    recomp_store64(c, FP - 8, NAMES_AT + 64 * (uint64_t)i);
    recomp_store64(c, SP + 200, entry[i].hash + shown_hash_shift);
    recomp_store64(c, FP - 88, FILE_AT);
    recomp_store32(c, FP - 32, 0xffffffffu);
    c->x[2] = FP - 8, c->x[4] = FP - 32, c->x[29] = FP, c->x[31] = SP;
}
void model_after(Ctx *c, int i) { instances[i] = c->x[0] != 0; out_ids[i] = (unsigned)recomp_load32(c, FP - 32); }
void f_80c1ba50(Ctx *c);
void f_83af4380(Ctx *c);

static unsigned long long H(int i) { return strtoull(getenv("BASE"), NULL, 10) + 7919ull * (unsigned)i; }
static void load_file(const char *path) {
    FILE *f = fopen(path, "rb");
    CHECK(f);
    CHECK(fread(mem + (FILE_AT - GUEST), 1, 0x30000, f) > 0);
    fclose(f);
}
static void read_layout(const char *path, uint64_t slot, int dynamic) {
    load_file(path);
    static const char *const kinds[9] = {"Animal_Hen_Meadow", "Animal_Hen_Pen_01", "EventRequestActor", "Npc_Village_002_Child", "Obj_Door_A_09",
                                         "Npc_Village_003_Child", "Obj_Plant_Grass_A_01", "Obj_Door_A_10", "Animal_Hen_Coop_01"};
    model_entries = dynamic ? 2 : 9;
    for (int i = 0; i < model_entries; i++) {
        entry[i].kind = dynamic ? (i ? "Animal_Hen_Meadow" : "EftLoc_Insects_Fly_00") : kinds[i];
        entry[i].hash = dynamic ? H(i) + 1 : H(i);
    }
    game_calls = 0;
    memset(instances, 0, sizeof instances), memset(out_ids, 0, sizeof out_ids);
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = slot;
    f_80c1ba50(&c);
}
static int says(const char *text) { return strstr(logbuf, text) != NULL; }
static void clear_log(void) { logbuf[0] = 0; }

int main(int argc, char **argv) {
    CHECK(argc == 3 && getenv("BASE"));
    const char *st = argv[1], *dy = argv[2];
    /* the log the page needs, then nothing asked: every entry is registered */
    read_layout(st, 7, 0);
    CHECK(game_calls == 9);
    for (int i = 0; i < 9; i++) CHECK(instances[i] && out_ids[i] == (unsigned)(0x101 + i));
    CHECK(says("reading the Static layout of Market_Child: 9 entries, 6 links"));
    CHECK(!says("left out"));
    /* a family off: the free entry goes; the two the layout ties (an event, a door) stay */
    CHECK(hos_oot_actors_command("!actors off Market_Child Animal_Hen_*") == 1);
    clear_log();
    read_layout(st, 7, 0);
    CHECK(game_calls == 8 && !instances[0] && out_ids[0] == 0xffffffff);   /* the registry's answer for a kind it cannot make */
    CHECK(instances[1] && instances[8] && instances[3] && instances[4]);
    CHECK(says("left out Animal_Hen_Meadow") && !says("left out Animal_Hen_Pen_01") && !says("left out Animal_Hen_Coop_01"));
    /* the game's thread logs the summary once, a second after the last entry */
    hos_oot_actors_tick(clock_ns + 500000000);
    CHECK(!says("3 families"));
    clock_ns += 2000000000;
    clear_log();
    hos_oot_actors_tick(clock_ns);
    CHECK(says("actors: Market_Child: 3 families, 9 placed, 3 never offered, 4 tied, 1 left out (load 2)"));
    clear_log();
    hos_oot_actors_tick(clock_ns + 1);
    CHECK(logbuf[0] == 0);
    /* forced: the tied ones go too; a rule for every area and every kind: still never a door or an event actor */
    CHECK(hos_oot_actors_command("!actors off Market_Child Animal_Hen_* force") == 1);
    read_layout(st, 7, 0);
    CHECK(game_calls == 6 && !instances[0] && !instances[1] && !instances[8] && instances[3] && instances[4]);
    CHECK(hos_oot_actors_command("!actors clear") == 1 && hos_oot_actors_command("!actors off * * force") == 1);
    read_layout(st, 7, 0);
    CHECK(game_calls == 3 && instances[2] && instances[4] && instances[7] && !instances[3] && !instances[5] && !instances[6]);
    CHECK(says("left out Npc_Village_002_Child") && says("left out Obj_Plant_Grass_A_01"));
    CHECK(!says("left out Obj_Door") && !says("left out EventRequestActor"));
    CHECK(hos_oot_actors_command("!actors clear") == 1);
    /* the menu's switch waits while the Debug tools are off, and is applied from the load after they are on */
    hos_oot_actors_set("Npc_Village_*", 1);
    debug_on = 0;
    read_layout(st, 7, 0);
    CHECK(game_calls == 9);
    debug_on = 1;
    read_layout(st, 7, 0);
    CHECK(game_calls == 8 && instances[3] && !instances[5]);   /* (the one at the door is tied: kept) */
    hos_oot_actors_set("Npc_Village_*", 0);
    read_layout(st, 7, 0);
    CHECK(game_calls == 9);
    /* a rule for another area does nothing here */
    CHECK(hos_oot_actors_command("!actors off Market_Adult Npc_Village_*") == 1);
    read_layout(st, 7, 0);
    CHECK(game_calls == 9);
    CHECK(hos_oot_actors_command("!actors clear") == 1);
    /* an entry that is not the file's (the hash read in the wrong place): the layout is counted from there and nothing is left out */
    CHECK(hos_oot_actors_command("!actors off Market_Child Npc_Village_*") == 1);
    clear_log();
    shown_hash_shift = 1;
    read_layout(st, 7, 0);
    shown_hash_shift = 0;
    CHECK(game_calls == 9 && says("is not the file's entry for its hash"));
    /* a layout that cannot be read: counted by nothing, none is left out */
    clear_log();
    {
        load_file(st);
        mem[FILE_AT - GUEST] = 'B';
        model_entries = 9;
        game_calls = 0;
        Ctx c;
        memset(&c, 0, sizeof c);
        c.x[0] = 9;
        f_80c1ba50(&c);
    }
    CHECK(game_calls == 9 && says("could not be read"));
    /* an entry of a layout the hook did not see begun is registered, not counted */
    {
        model_entries = 0;
        Ctx c;
        memset(&c, 0, sizeof c);
        c.x[20] = 77, c.x[2] = FP - 8, c.x[4] = FP - 32, c.x[29] = FP, c.x[31] = SP;
        game_calls = 0;
        hos_oot_actor_add(&c, f_83b072b0);
        CHECK(game_calls == 1);
    }
    /* the Dynamic layout after the Static one adds to the area's counts; the same Static again is a new load */
    CHECK(hos_oot_actors_command("!actors clear") == 1);
    read_layout(st, 11, 0);
    read_layout(dy, 12, 1);
    MkwVkActorRow rows[8];
    char where[64];
    int32_t never = -1;
    int n = hos_oot_actors_list(rows, 8, where, sizeof where, &never);
    CHECK(!strcmp(where, "Market_Child") && n == 4 && never == 3);
    CHECK(!strcmp(rows[0].name, "Animal_Hen_*") && rows[0].total == 4 && rows[0].tied == 2 && rows[0].gone == 0 && rows[0].state == 0);
    CHECK(!strcmp(rows[1].name, "Npc_Village_*") && rows[1].total == 2 && rows[1].tied == 1);
    hos_oot_actors_set("Npc_Village_*", 1);
    n = hos_oot_actors_list(rows, 8, where, sizeof where, &never);
    CHECK(rows[1].state == 1 && rows[0].state == 0);
    CHECK(hos_oot_actors_list(rows, 1, where, sizeof where, NULL) == 4);                       /* the room is cut, the count is not */
    read_layout(st, 11, 0);
    n = hos_oot_actors_list(rows, 8, where, sizeof where, &never);
    CHECK(n == 3 && rows[0].total == 3 && rows[1].gone == 1);                                   /* afresh: the Dynamic layout's entries are gone */
    area = "";
    CHECK(hos_oot_actors_list(rows, 8, where, sizeof where, &never) == 0 && where[0] == 0 && never == 0);
    area = "Market_Child";
    hos_oot_actors_set(NULL, 1);
    /* the list and reload commands, and a line that is not this command's */
    clear_log();
    CHECK(hos_oot_actors_command("!actors list") == 1 && says("actors: Market_Child: 3 families") && says("actors:   Npc_Village_* placed 2 tied 1 left out 1 off"));
    CHECK(says("rule Market_Child Npc_Village_* off (menu)"));
    CHECK(hos_oot_actors_command("!actors reload") == 1 && reloads == 1 && says("reload asked"));
    reload_ok = 0;
    clear_log();
    CHECK(hos_oot_actors_command("!actors reload") == 1 && says("reload refused"));
    clear_log();
    CHECK(hos_oot_actors_command("!actors off Market_Child Obj_Door_*") == 1 && says("not done: never offered"));
    CHECK(hos_oot_actors_command("!cheat 3") == 0 && hos_oot_actors_command("2:A,3:B") == 0 && hos_oot_actors_command("!actorsoff") == 0);
    /* the registry's other callers are not ours: f_83af4380 is as the game wrote it */
    {
        Ctx c;
        memset(&c, 0, sizeof c);
        c.x[4] = FP - 32, c.x[29] = FP, c.x[31] = SP;
        game_calls = 0;
        f_83af4380(&c);
        CHECK(game_calls == 1 && c.x[0] != 0);
    }
    puts("actor layout hook: rules, ties, force, never offered, menu and Debug tools, fail-safes, loads, page, commands ok");
    return 0;
}
'''


def check_patch():
    out, counts, lines = patch_text()
    assert counts["actor layout hook"] == 1, counts
    assert out.count("hos_oot_actors_layout(c);") == 1 and out.count("hos_oot_actor_add(c, f_83b072b0);") == 1
    head = out[out.index(HEAD):]
    assert head.startswith(HEAD + "    hos_oot_actors_layout(c);"), "the call is the reader's first"
    assert "c->x[30] = 0x80c1beacULL; hos_oot_actor_add(c, f_83b072b0);" in out
    assert "c->x[30] = 0x83af43f8ULL; f_83b072b0(c);" in out, "another caller of the registry is left as it is"
    assert out.count("void hos_oot_actors_layout(Ctx *A64_NOESC c);") == 1 and out.count('#include "a64.h"') == 1
    assert any("actor" in line for line in lines)
    again, counts2, lines2 = oot_patches.patch_file(out, "code_009.c", True)
    assert again == out and counts2["actor layout hook"] == 1 and not any("actor" in line for line in lines2), "a second run changes nothing"
    plain, counts3, _ = oot_patches.patch_file(LIFTED, "code_009.c", False)
    assert plain == LIFTED and counts3["actor layout hook"] == 0, "another build's functions are not changed"
    drift = LIFTED.replace(CALL, "c->x[30] = 0x80c1beacULL; f_83b072b1(c);")
    left, counts4, _ = oot_patches.patch_file(drift, "code_009.c", True)
    assert left == drift and counts4["actor layout hook"] == 0, "no call to hook: not even the head is touched"
    twice = LIFTED.replace(CALL, CALL + "\n" + CALL)
    left, counts5, _ = oot_patches.patch_file(twice, "code_009.c", True)
    assert left == twice and counts5["actor layout hook"] == 0, "two calls: not once, nothing is guessed"
    nohead = LIFTED.replace("void f_80c1ba50(Ctx *__restrict A64_NOESC c) {", "void f_80c1ba51(Ctx *__restrict A64_NOESC c) {")
    left, counts6, _ = oot_patches.patch_file(nohead, "code_009.c", True)
    assert left == nohead and counts6["actor layout hook"] == 0
    # the lift's report names a missing hook, and a once-found one is quiet
    for found, warn in ((0, True), (1, False), (2, True)):
        buf = io.StringIO()
        with redirect_stdout(buf):
            oot_patches.report(["code_009.c"], [collections.Counter({"actor layout hook": found})], True)
        assert ("the actor layout hook was found %d times" % found in buf.getvalue()) == warn, buf.getvalue()
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    patched = check_patch()
    print("patch: the layout reader's head and its one registry call hooked, nothing else, once")
    with tempfile.TemporaryDirectory(prefix="actor-hook-") as tmp:
        tmp = Path(tmp)
        for name, text in STUBS.items():
            (tmp / "host").mkdir(exist_ok=True)
            (tmp / "host" / name).write_text(text, encoding="utf-8")
        for name in ("oot_actors.c", "oot_actor_filter.h", "oot_actor_ties.h", "oot_byml.h"):
            shutil.copy(ROOT / "host" / name, tmp / "host" / name)
        (tmp / "gpu" / "vk").mkdir(parents=True)
        (tmp / "gpu" / "render").mkdir(parents=True)
        for rel in ("gpu/vk/vk_api.h", "gpu/vk/progress_api.h", "gpu/render/rx_nvn.h", "gpu/render/nvn_api.h"):
            shutil.copy(ROOT / rel, tmp / rel)
        (tmp / "host" / "lifted.c").write_text(patched, encoding="utf-8")
        (tmp / "host" / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        (tmp / "static.byml").write_bytes(T.build(T.static_layout()))
        (tmp / "dynamic.byml").write_bytes(T.build(T.dynamic_layout()))
        exe = tmp / "hook.exe"
        subprocess.run([args.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(tmp / "host"), str(tmp / "host" / "oot_actors.c"),
                        str(tmp / "host" / "lifted.c"), str(tmp / "host" / "fixture.c"), "-o", str(exe)], check=True)
        import os
        env = dict(os.environ, BASE=str(int(T.HASHES["a"])))
        subprocess.run([str(exe), str(tmp / "static.byml"), str(tmp / "dynamic.byml")], check=True, env=env)


if __name__ == "__main__":
    main()
