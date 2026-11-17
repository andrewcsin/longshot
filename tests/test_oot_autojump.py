"""Auto-jump: the row, its option id, and the four patch sites (nx2/oot_patches.py patch_autojump) without a game dump;
host/oot_autojump.c compiled with a stub option: off never jumps, on a roll always and a walk only above 5.0."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches as patches


def need(ok, why):
    if not ok:
        print("FAIL: " + why)
        sys.exit(1)


def lifted():
    """The four sites as the lift writes them, each in its own function."""
    return ('#include "a64.h"\n'
            + patches.AUTOJUMP_HEAD + patches.AUTOJUMP_OLD + "}\n"
            + patches.ROLLJUMP_HEAD + patches.ROLLBUSY_OLD + patches.ROLLJUMP_OLD + "}\n"
            + patches.ROLLHELP_HEAD + patches.ROLLHELP_OLD + "}\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    options = (ROOT / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    need("enum { HOS_OPT_AUTO_JUMP = 73 };" in api, "Auto-jump is not option id 73")
    need("int auto_jump = 0;" in options, "Auto-jump does not default off")
    need('{TAB_GAMEPLAY, "Auto-jump", &opts.auto_jump, 0, 1, 1, tx_onoff,' in menu, "no Auto-jump row in Gameplay")
    need("if (id == HOS_OPT_AUTO_JUMP) return opts.auto_jump;" in replay, "the host is not told the row")

    source = lifted()
    made, found = patches.patch_autojump(source)
    need(found == 4, "patched %d of the 4 sites" % found)
    need(made.count(patches.AUTOJUMP_DECL) == 1, "hos_oot_autojump is not declared once")
    need(patches.patch_autojump(made) == (made, 4), "a second pass changed the patched text")
    for old in (patches.AUTOJUMP_OLD, patches.ROLLBUSY_OLD, patches.ROLLJUMP_OLD, patches.ROLLHELP_OLD):
        need(old not in made, "a site was left as the lift wrote it")
    # Every site asks the host; with the row off each keeps the game's own pick (Fall).
    need(made.count("hos_oot_autojump(") == 5, "a site does not ask hos_oot_autojump")
    need("(hos_oot_autojump(0, _sp) ? 50 : 51)" in made, "the walk site does not keep Fall (+51) when told no")
    need("hos_oot_autojump(1, 0) ? 0x3fULL : 0x43ULL" in made, "the roll site does not keep Fall (0x43) when told no")
    # A changed anchor is left alone, and other functions are not touched.
    moved = source.replace(patches.AUTOJUMP_HEAD, "void f_00000000(Ctx *__restrict A64_NOESC c) {\n")
    need(patches.patch_autojump(moved)[1] == 3, "the walk site was patched outside f_808170d0")
    need(patches.patch_autojump('#include "a64.h"\nvoid f_1(Ctx *c) {\n}\n')[1] == 0, "patched a file with no site")
    need(patches.patch_file(source, "code_006_1.c")[0] == made, "patch_file does not apply auto-jump")

    host = (ROOT / "host/oot_autojump.c").read_text(encoding="utf-8")
    host = "\n".join(line for line in host.splitlines() if not line.startswith("#include"))
    test_c = r'''
#include <assert.h>
enum { HOS_OPT_AUTO_JUMP = 73 };
static int row;
int rx_option(int id, int otherwise) { assert(id == 73 && otherwise == 0); return row; }
''' + host + r'''
int main(void) {
    row = 0;
    assert(!hos_oot_autojump(1, 0) && !hos_oot_autojump(0, 9.0f) && !hos_oot_autojump(0, -1));
    row = 1;
    assert(hos_oot_autojump(1, 0) && hos_oot_autojump(1, -1));
    assert(hos_oot_autojump(0, 5.31f) && !hos_oot_autojump(0, 4.5f) && !hos_oot_autojump(0, 5.0f));
    assert(!hos_oot_autojump(0, -1));   /* (no controller found: fall, as the game does) */
    return 0;
}
'''
    with tempfile.TemporaryDirectory() as tmp:
        c = Path(tmp) / "autojump.c"
        exe = Path(tmp) / "autojump.exe"
        c.write_text(test_c, encoding="utf-8")
        r = subprocess.run([args.cc, "-std=c11", "-Wall", "-Werror", str(c), "-o", str(exe)], capture_output=True, text=True)
        need(r.returncode == 0, "the host decision does not compile:\n" + r.stdout + r.stderr)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        need(r.returncode == 0, "the host decision is wrong:\n" + r.stdout + r.stderr)
    print("PASS: Auto-jump row id 73, off by default; four sites patched once each, the game's fall kept when off; "
          "a roll jumps, a walk only above 5.0")


if __name__ == "__main__":
    main()
