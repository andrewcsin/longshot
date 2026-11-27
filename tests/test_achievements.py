"""Unit tests for the local achievements engine (game/achievements.c; no game, no GPU).

Tests:
- Binary achievement unlocking and idempotency (no duplicate toasts or timestamp overwrites).
- Monotonic progress clamping and automatic unlock on reaching target.
- Cheat-pause and session-taint blocking unlocks/progress until GAME_ACH_ACTIVE resumes.
- Toast ring buffer FIFO order and overflow eviction (>16 queued toasts).
- Atomic JSON save/load round-trip, corrupt/empty file resilience, and unknown-ID tolerance.

    python -I -B tests/test_achievements.py [--cc clang]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

HARNESS = r'''#include "achievements.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

static const AchievementDef TEST_DEFS[] = {
    {"first_sword", "Hero's Beginning", "Obtain the Kokiri Sword.", GAME_ACH_STORY, 10, 0, 1},
    {"skull_100", "Master of the House", "Collect 100 Gold Skulltula Tokens.", GAME_ACH_COLLECTIBLES, 75, 0, 100},
    {"secret_end", "Legend of Hyrule", "Finish the game.", GAME_ACH_STORY, 100, 1, 1},
};

static AchievementDef MANY_DEFS[24];
static char MANY_IDS[24][16];

int main(int argc, char** argv) {
    CHECK(argc >= 2);
    const char* dir = argv[1];
    char path[512];
    snprintf(path, sizeof path, "%s/longshot_achievements.json", dir);

    /* 1. Binary unlock + idempotency */
    achievements_register(TEST_DEFS, 3);
    achievements_reset_state();
    achievements_set_path(path);

    int u = -1, tot = -1, pe = -1, pt = -1, paused = -1;
    CHECK(game_achievements_summary(&u, &tot, &pe, &pt, &paused));
    CHECK(u == 0 && tot == 3 && pe == 0 && pt == 185 && paused == GAME_ACH_ACTIVE);

    CHECK(achievements_unlock("first_sword") == 1);
    CHECK(achievements_unlock("first_sword") == 0);   /* idempotent */
    CHECK(achievements_is_unlocked("first_sword") == 1);

    GameAchievementInfo info;
    CHECK(game_achievements_info(0, &info));
    CHECK(info.unlocked == 1 && info.unlocked_at > 0 && info.progress == 1 && info.target == 1);

    GameAchievementToast toast;
    CHECK(game_achievements_poll_toast(&toast) == 1);
    CHECK(strcmp(toast.id, "first_sword") == 0 && toast.points == 10);
    CHECK(game_achievements_poll_toast(&toast) == 0);   /* no duplicate toast */

    /* 2. Progress clamping and target unlock */
    CHECK(achievements_set_progress("skull_100", 42) == 0);
    CHECK(game_achievements_info(1, &info));
    CHECK(info.unlocked == 0 && info.progress == 42 && info.target == 100);
    CHECK(achievements_set_progress("skull_100", 17) == 0);   /* monotonic: ignores lower */
    CHECK(game_achievements_info(1, &info));
    CHECK(info.progress == 42);
    CHECK(achievements_set_progress("skull_100", 120) == 1);  /* clamps to 100 and unlocks */
    CHECK(game_achievements_info(1, &info));
    CHECK(info.unlocked == 1 && info.progress == 100);
    CHECK(game_achievements_poll_toast(&toast) == 1);
    CHECK(strcmp(toast.id, "skull_100") == 0);

    /* 3. Cheat pause & session taint blocking */
    achievements_set_paused(GAME_ACH_PAUSED_CHEAT_ACTIVE);
    CHECK(achievements_unlock("secret_end") == 0);
    CHECK(achievements_is_unlocked("secret_end") == 0);
    achievements_set_paused(GAME_ACH_PAUSED_SESSION_TAINTED);
    CHECK(achievements_unlock("secret_end") == 0);
    CHECK(achievements_is_unlocked("secret_end") == 0);
    achievements_set_paused(GAME_ACH_ACTIVE);
    CHECK(achievements_unlock("secret_end") == 1);
    CHECK(game_achievements_poll_toast(&toast) == 1);

    /* 4. JSON persistence round-trip */
    CHECK(achievements_save(path) == 1);
    achievements_reset_state();
    CHECK(achievements_is_unlocked("first_sword") == 0);
    achievements_load(path);
    CHECK(achievements_is_unlocked("first_sword") == 1);
    CHECK(achievements_is_unlocked("skull_100") == 1);
    CHECK(achievements_is_unlocked("secret_end") == 1);
    CHECK(game_achievements_summary(&u, &tot, &pe, &pt, &paused));
    CHECK(u == 3 && pe == 185);

    /* 5. Corrupt & unknown-ID resilience */
    FILE* cf = fopen(path, "wb");
    CHECK(cf != NULL);
    fputs("{\"version\":1,\"unlocked\":{\"unknown_id\":{\"at\":123},\"first_sword\":{\"at\":999}},\"progress\":{\"unknown_p\":5,\"skull_100\":55}}", cf);
    fclose(cf);
    achievements_reset_state();
    achievements_load(path);
    CHECK(achievements_is_unlocked("first_sword") == 1);
    CHECK(game_achievements_info(0, &info) && info.unlocked_at == 999);
    CHECK(game_achievements_info(1, &info) && !info.unlocked && info.progress == 55);

    cf = fopen(path, "wb");
    CHECK(cf != NULL);
    fputs("{corrupt truncated", cf);
    fclose(cf);
    achievements_reset_state();
    achievements_load(path);
    CHECK(achievements_is_unlocked("first_sword") == 0);

    /* 6. Toast ring buffer overflow (>16 unlocks keep newest 16 in FIFO order) */
    for (int i = 0; i < 20; i++) {
        snprintf(MANY_IDS[i], sizeof MANY_IDS[i], "ach_%02d", i);
        MANY_DEFS[i] = (AchievementDef){MANY_IDS[i], MANY_IDS[i], "desc", GAME_ACH_STORY, 5, 0, 1};
    }
    achievements_register(MANY_DEFS, 20);
    achievements_set_path("");
    for (int i = 0; i < 20; i++) CHECK(achievements_unlock(MANY_IDS[i]) == 1);
    for (int i = 4; i < 20; i++) {
        CHECK(game_achievements_poll_toast(&toast) == 1);
        CHECK(strcmp(toast.id, MANY_IDS[i]) == 0);
    }
    CHECK(game_achievements_poll_toast(&toast) == 0);

    /* 7. Reset & persist cleared state */
    achievements_register(TEST_DEFS, 3);
    achievements_set_path(path);
    CHECK(achievements_unlock("first_sword") == 1);
    CHECK(achievements_set_progress("skull_100", 25) == 0);
    CHECK(achievements_clear_and_save() == 1);
    CHECK(achievements_is_unlocked("first_sword") == 0);
    CHECK(game_achievements_poll_toast(&toast) == 0);
    achievements_reset_state();
    achievements_load(path);
    CHECK(achievements_is_unlocked("first_sword") == 0);
    CHECK(game_achievements_info(1, &info) && info.progress == 0);

    printf("PASS: achievements engine tests\n");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--cc", default="clang")
    args, _ = parser.parse_known_args()
    with tempfile.TemporaryDirectory(prefix="ach-test-") as tmp:
        t = Path(tmp)
        main_c = t / "main.c"
        exe = t / "test_ach.exe"
        main_c.write_text(HARNESS, encoding="utf-8")
        cmd = [args.cc, "-x", "c", "-std=c11", "-Wall", "-Wextra", "-Werror", "-DACHIEVEMENTS_STANDALONE",
               "-I" + str(ROOT / "game"), str(ROOT / "game" / "achievements.c"), str(main_c), "-o", str(exe)]
        if sys.platform != "win32":
            cmd.append("-pthread")
        subprocess.run(cmd, check=True)
        out = subprocess.run([str(exe), str(t)], check=True, capture_output=True, encoding="utf-8")
        print(out.stdout.strip())


if __name__ == "__main__":
    main()
