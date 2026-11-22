"""The real mod-layer damage queue: separate hits, setters, limits, validation and refused targets.

    python -I tests/test_modapi_damage.py --cc clang
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block, between

PRE = r'''
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "actors.h"
typedef int lsapi_permission;
typedef int lsapi_status;
typedef struct { int unused; } ModRt;
typedef struct { ModRt *mod; } lsapi_ctx;
typedef struct { uint32_t id, generation; } lsapi_handle;
enum { LSAPI_OK, LSAPI_E_ARGUMENT, LSAPI_E_LIMIT, LSAPI_PERM_ACTORS_WRITE };
static int play = 1, writable = 1;
static GameActor target = {.type="Enemy_Octorok"}, source = {.type="Player"};
static int in_play(lsapi_ctx *ctx) { (void)ctx; return play; }
static void modrt_message(lsapi_ctx *ctx, const char *fmt, ...) { (void)ctx; (void)fmt; }
const GameActor *game_actors_find(uint32_t id, uint32_t gen) {
    return id == 1 && gen == 1 ? &target : id == 2 && gen == 1 ? &source : NULL;
}
int game_actor_can_write(uint32_t id, uint32_t gen, unsigned what) {
    (void)id; (void)gen; (void)what; return writable;
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
'''
POST = r'''
int main(void) {
    ModRt mod; lsapi_ctx ctx = {&mod}; lsapi_handle a = {1, 1}, from = {2, 1}; bool took = false;
    CHECK(lsapi_impl_actors_damage(&ctx, a, 2, from, &took) == LSAPI_OK && took);
    CHECK(lsapi_impl_actors_damage(&ctx, a, 3, from, &took) == LSAPI_OK && took);
    CHECK(nqueued == 2 && queued[0].w.damage == 2 && queued[1].w.damage == 3 &&
          queued[0].w.damage_source_id == 2 && queued[0].w.damage_source_generation == 1);
    GameActorWrite setter = {.id=1, .generation=1, .what=GAME_ACTOR_WRITE_LIFE, .life=7};
    CHECK(queue_write(&ctx, a, &setter) == LSAPI_OK);
    setter.life = 6;
    CHECK(queue_write(&ctx, a, &setter) == LSAPI_OK);
    CHECK(nqueued == 3 && queued[2].w.life == 6 && queued[0].w.damage == 2);
    for (int i = 3; i < 64; i++) CHECK(lsapi_impl_actors_damage(&ctx, a, 1, from, &took) == LSAPI_OK && took);
    CHECK(lsapi_impl_actors_damage(&ctx, a, 1, from, &took) == LSAPI_E_LIMIT && !took && nqueued == 64);
    nqueued = 0;
    CHECK(lsapi_impl_actors_damage(&ctx, a, 0, from, &took) == LSAPI_E_ARGUMENT && !took);
    CHECK(lsapi_impl_actors_damage(&ctx, a, 65536, from, &took) == LSAPI_E_ARGUMENT && !took);
    CHECK(lsapi_impl_actors_damage(&ctx, a, 1, a, &took) == LSAPI_E_ARGUMENT && !took);
    from.generation = 2;
    CHECK(lsapi_impl_actors_damage(&ctx, a, 1, from, &took) == LSAPI_OK && !took);
    from.generation = 1;
    play = 0;
    CHECK(lsapi_impl_actors_damage(&ctx, a, 1, from, &took) == LSAPI_OK && !took);
    play = 1; writable = 0;
    CHECK(lsapi_impl_actors_damage(&ctx, a, 1, from, &took) == LSAPI_OK && !took);
    writable = 1; a.generation = 2;
    CHECK(lsapi_impl_actors_damage(&ctx, a, 1, from, &took) == LSAPI_OK && !took && !nqueued);
    puts("PASS: mod-layer native damage validation, separate requests, setters and limits");
}
'''

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    source = (ROOT / "host/modapi/actors.c").read_text(encoding="utf-8")
    parts = [PRE, between(source, "#define WRITES_PER_MOD", "static int in_play(")]
    for marker in ("static lsapi_status queue_write_as(", "static lsapi_status queue_write(",
                   "static lsapi_status queue_checked(", "lsapi_status lsapi_impl_actors_damage("):
        parts.append(block(source, marker))
    parts.append(POST)
    with tempfile.TemporaryDirectory(prefix="modapi-damage-") as folder:
        folder = Path(folder)
        cfile, exe = folder / "test.c", folder / "test.exe"
        cfile.write_text("\n".join(parts), encoding="utf-8")
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host/game"),
                        str(cfile), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

if __name__ == "__main__":
    main()
