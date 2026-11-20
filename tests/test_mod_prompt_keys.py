"""The permission prompt's keys (gpu/vk/vk_menu.cpp prompt_keys), cut from the source and run (no game required).

What the player was pressing in the game as a prompt appears must not answer it: the prompt takes nothing for 0.75 s,
then nothing until every key, button and mouse button is up; a move and a confirm in one tick take the move alone; Allow
is a confirm on Allow (never the default) or a click on it; Back is Not now; a new prompt (its serial) starts over at Not
now. And by text, in menu_tick: the prompt is given fresh presses only (not a held key's repeats, not RX_VK_MENU_SCRIPT's,
not the tab keys), answers by its serial, and nothing else on the menu's page sees its keys.

    python -I -B tests/test_mod_prompt_keys.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import srccut   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

FIXTURE = r"""
#include <cstdint>
#include <cstdio>
%BODY%
static int failed;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); failed++; } } while (0)
static const int64_t MS = 1000000;
static PromptKeys at(uint32_t serial, int64_t ms) { PromptKeys k{}; k.serial = serial, k.now = ms * MS, k.hover = -1; return k; }

int main() {
    PromptState st;
    // a confirm held from the game as it appears, and pressed again before 0.75 s: nothing
    PromptKeys k = at(7, 0);
    k.confirm = true, k.any_held = true;
    CHECK(prompt_keys(st, k) == PROMPT_NONE);
    k = at(7, 300), k.right = true;
    CHECK(prompt_keys(st, k) == PROMPT_NONE && st.sel == 0);
    k = at(7, 500), k.back = true;
    CHECK(prompt_keys(st, k) == PROMPT_NONE);
    // past 0.75 s but a key still held: still nothing; the first tick all up arms it, and takes nothing itself
    k = at(7, 800), k.confirm = true, k.any_held = true;
    CHECK(prompt_keys(st, k) == PROMPT_NONE && !st.armed);
    k = at(7, 820), k.confirm = true;
    CHECK(prompt_keys(st, k) == PROMPT_NONE && st.armed);
    // a move and a confirm in one tick: the move alone
    k = at(7, 840), k.right = true, k.confirm = true;
    CHECK(prompt_keys(st, k) == PROMPT_NONE && st.sel == 1);
    // two moves: back on Not now, so a confirm is Not now (Allow is never the default)
    k = at(7, 860), k.left = true;
    CHECK(prompt_keys(st, k) == PROMPT_NONE && st.sel == 0);
    k = at(7, 880), k.confirm = true;
    CHECK(prompt_keys(st, k) == PROMPT_DENY);
    // a new prompt starts over: Not now, and the quiet time again
    k = at(8, 900), k.right = true;
    CHECK(prompt_keys(st, k) == PROMPT_NONE && st.sel == 0 && !st.armed);
    k = at(8, 1700);
    CHECK(prompt_keys(st, k) == PROMPT_NONE && st.armed);
    k = at(8, 1720), k.down = true;
    CHECK(prompt_keys(st, k) == PROMPT_NONE && st.sel == 1);
    k = at(8, 1740), k.confirm = true;
    CHECK(prompt_keys(st, k) == PROMPT_ALLOW);
    // Back is Not now wherever the selection is; a click answers by its button
    st = PromptState{};
    k = at(9, 0); prompt_keys(st, k);
    k = at(9, 800); prompt_keys(st, k);
    k = at(9, 820), k.up = true; prompt_keys(st, k);
    k = at(9, 840), k.back = true;
    CHECK(prompt_keys(st, k) == PROMPT_DENY);
    st = PromptState{};
    k = at(10, 0); prompt_keys(st, k);
    k = at(10, 800); prompt_keys(st, k);
    k = at(10, 820), k.click_allow = true;
    CHECK(prompt_keys(st, k) == PROMPT_ALLOW);
    // no prompt: nothing
    k = at(0, 5000), k.confirm = true;
    CHECK(prompt_keys(st, k) == PROMPT_NONE);
    if (failed) return 1;
    std::printf("ok\n");
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    failures = []
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    body = srccut.between(menu, "// ---- (longshot) the permission prompt's keys",
                          "// ---- (end of the permission prompt's keys) ----", "gpu/vk/vk_menu.cpp")
    tick = srccut.between(menu, "        if (page == 6) {\n            // (only the player's own fresh presses",
                          "    // (closing with a setting that takes", "gpu/vk/vk_menu.cpp")
    for want, why in (("k.up = unscripted[1] && !repeated[1]", "the prompt takes a held key's repeats"),
                      ("k.confirm = unscripted[7]", "the prompt takes RX_VK_MENU_SCRIPT's presses"),
                      ("host->mod_prompt_answer(pr.serial, a == PROMPT_ALLOW);", "the answer does not name its prompt"),
                      ("for (int i = 0; i < K_N; i++) press[i] = false;", "the menu's page sees the prompt's keys")):
        if want not in tick:
            failures.append("gpu/vk/vk_menu.cpp menu_tick: %s" % why)
    if "tab_left" in tick.split("for (int i = 0; i < K_N; i++) press[i] = false;")[0]:
        failures.append("gpu/vk/vk_menu.cpp menu_tick: the tab keys move the prompt's selection")
    with tempfile.TemporaryDirectory(prefix="prompt-keys-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture.cpp").write_text(FIXTURE.replace("%BODY%", body), encoding="utf-8")
        exe = tmp / "fixture"
        subprocess.run([a.cxx, "-std=c++20", str(tmp / "fixture.cpp"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        if r.returncode:
            failures.append("prompt_keys: %s" % r.stdout.strip())
    for f in failures:
        print("FAIL:", f)
    if failures:
        sys.exit(1)
    print("PASS: the permission prompt takes only the player's fresh, deliberate presses")


if __name__ == "__main__":
    main()
