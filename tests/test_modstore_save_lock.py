"""The script mods' storage lets go of the save lock it takes to name the save folder, without a game
(host/modapi/storage.c save_user).

hos_fs_save_root (host/nn_fs.c, #607's staged saves) answers the save folder with the save lock held, shared, for a
caller that reads the folder's files (the control bridge), which lets go of it with hos_fs_save_end. storage.c's
save_user, which wants only the folder's name (the user id, in storage.save's path), kept it: the game's next exclusive
take of the lock, its next open of a save file, then waited for ever. The game reads a slot's progress.sav (a load: the
storage's MODSTORE_READ), the save thread opens the next file and the game stays on the loading screen, mods or none.

save_user and slash are cut from the real source (tests/srccut.py) and compiled with stand-ins for the save lock's two
calls, which count the holds:

- a save folder mounted: the user id answered, and the lock let go;
- none mounted yet (hos_fs_save_root 0: it holds nothing): "default", and nothing let go that was not held.

    python -I tests/test_modstore_save_lock.py [--cc gcc]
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

HARNESS = r'''
#include <stdio.h>
#include <string.h>
#define MODSTORE_PATH 1024

/* the stand-in save lock: holds taken by hos_fs_save_root, let go by hos_fs_save_end */
static int holds, mounted, ends_unheld;
int hos_fs_save_root(char *out, size_t cap) {
    if (!mounted) return 0;   /* (as nn_fs.c: no save folder, nothing held) */
    snprintf(out, cap, "C:\\Users\\me\\Longshot\\user\\save-work\\5a3c9e1f0b7d24680000000000000001");
    holds++;
    return 1;
}
void hos_fs_save_end(void) {
    if (holds) holds--;
    else ends_unheld++;
}

@CUT@

#define CHECK(x) do { if (!(x)) { printf("FAIL: %s\n", #x); return 1; } } while (0)
int main(void) {
    char user[160];
    mounted = 1;
    save_user(user, sizeof user);
    CHECK(!strcmp(user, "5a3c9e1f0b7d24680000000000000001"));
    CHECK(holds == 0);
    save_user(user, sizeof user);
    CHECK(holds == 0);
    mounted = 0;
    save_user(user, sizeof user);
    CHECK(!strcmp(user, "default"));
    CHECK(holds == 0 && ends_unheld == 0);
    printf("ok\n");
    return 0;
}
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    src = (ROOT / "host" / "modapi" / "storage.c").read_text(encoding="utf-8")
    cut = block(src, "static void slash(char *p) {") + "\n" + block(src, "static void save_user(char *out, size_t cap) {")
    with tempfile.TemporaryDirectory(prefix="modstore-lock-") as tmp:
        tmp = Path(tmp)
        c = tmp / "t.c"
        c.write_text(HARNESS.replace("@CUT@", cut), encoding="utf-8")
        exe = tmp / ("t.exe" if os.name == "nt" else "t")
        subprocess.run([a.cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "save_user and the save lock: %s%s" % (r.stdout, r.stderr))
    print("PASS: the mods' storage names the save folder and lets go of the save lock it took for that")


if __name__ == "__main__":
    main()
