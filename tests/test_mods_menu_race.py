"""The Insert menu's Mods tab against a game thread that reloads the list while the menu works on it, without a game.

The game's thread rewrites the host's mod rows when the mods folder or mods.json change (a rescan reorders, adds, drops
rows, and rewrites their strings), while the renderer's thread draws the tab and acts on its keys. The tab must act on
the mod the player saw: Right on b's switch turns b on, whatever row b is in by then.

tests/test_mods_menu.py's fixture (gpu/vk/vk_menu.cpp's Mods tab as it is, cut from "bool can_mods() {", over a fake
host) is driven here with one more fake: a reload (b and c trade places in the host's list) made by the game thread
right after the renderer's k-th call for a mod's row during the press, for every k (tests/interleave.h's idea, at the
host's calls), and once before the press. Where the renderer has the host's published snapshot of the Mods page
(gpu/vk/mods_view.cpp, MkwVkHost version 46: mods_snapshot and the edits by id), the fake host publishes one as the frame
begins, built from its list then, and applies an edit to the mod its id names; the reload then cuts in after the k-th of
the view's own answers to the tab's calls for a row (the path the tab reads by then), and publishes the list as it is after
it, as the host does. A press that reads no row where the reload can cut in fails: nothing would have raced it.

    python -I -B tests/test_mods_menu_race.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_mods_menu  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cxx", "{cxx}"]

MAIN = r'''
/* ---- the game thread's reload, at the renderer's k-th call for a row ---- */
static int calls, reload_at, reloaded;
static void reload() {   /* (a rescan: b and c trade places in the host's list) */
    std::swap(fmods[1], fmods[2]);
    reloaded = 1;
}
static int racing_mod_info(int i, const char** name, const char** detail, const char** note, int* on) {
    const int r = mod_info(i, name, detail, note, on);
    if (++calls == reload_at && !reloaded) reload();   /* (right after the renderer read row i) */
    return r;
}
#if HAVE_MODS_VIEW
/* (version 46: the host's snapshot of the Mods page, built on the game thread from its list as it is then, and the edits
   by id it resolves there. Each snapshot is a block of its own, never written again once published, as host/mods.c's: the
   reload publishes a new one, which the renderer takes only at its next frame) */
struct SnapBlock {
    std::vector<MkwVkModRow> rows;
    std::vector<std::string> ids;
    MkwVkModsSnapshot s{};
};
static std::vector<std::unique_ptr<SnapBlock>> blocks;
static uint64_t snap_serial, snap_edits;
static const MkwVkModsSnapshot* fresh;
static void publish() {
    auto b = std::make_unique<SnapBlock>();
    b->rows.assign(nmods, MkwVkModRow{});
    for (int i = 0; i < nmods; i++) b->ids.push_back(fmods[i].name);
    for (int i = 0; i < nmods; i++)
        b->rows[i].id = b->ids[i].c_str(), b->rows[i].detail = "", b->rows[i].note = "", b->rows[i].warning = "",
        b->rows[i].dependent_names = "", b->rows[i].enabled = fmods[i].on;
    b->s = MkwVkModsSnapshot{};
    b->s.serial = ++snap_serial, b->s.edits = snap_edits, b->s.count = nmods, b->s.rows = b->rows.data();
    fresh = &b->s;
    blocks.push_back(std::move(b));
}
#if SNAP_READING
static const MkwVkModsSnapshot* mods_snapshot(int reading) {   /* (whether the renderer read rows: the fake builds anyway) */
    (void)reading;
#else
static const MkwVkModsSnapshot* mods_snapshot() {
#endif
    const MkwVkModsSnapshot* s = fresh;
    fresh = nullptr;
    return s;
}
/* (the view's own answers to the tab's calls for a row, mods_view_install's: the game thread's reload cut in right after the
   renderer's k-th of them, as above for an older host's) */
static int (*view_mod_info)(int, const char**, const char**, const char**, int*);
static int (*view_mod_code)(int, const char**);
static int (*view_mod_build)(int);
static int (*view_mod_live)(int);
static int (*view_mod_page)(int, MkwVkModPage*);
static int (*view_mod_dependents)(int, const char**);
static void cut_in() {
    if (++calls == reload_at && !reloaded) reload(), publish();   /* (the game thread reloads, and publishes the list then) */
}
static int racing_view_info(int i, const char** n, const char** d, const char** no, int* on) {
    const int r = view_mod_info(i, n, d, no, on);
    cut_in();
    return r;
}
static int racing_view_code(int i, const char** w) { const int r = view_mod_code(i, w); cut_in(); return r; }
static int racing_view_build(int i) { const int r = view_mod_build(i); cut_in(); return r; }
static int racing_view_live(int i) { const int r = view_mod_live(i); cut_in(); return r; }
static int racing_view_page(int i, MkwVkModPage* p) { const int r = view_mod_page(i, p); cut_in(); return r; }
static int racing_view_dependents(int i, const char** n) { const int r = view_mod_dependents(i, n); cut_in(); return r; }
static void mod_edit_id(const char* id, int op) {
    snap_edits++;
    for (int i = 0; i < nmods; i++)
        if (!strcmp(fmods[i].name, id)) return mod_edit(i, op);
}
static void mod_setting_set_id(const char*, const char*, const char*) { snap_edits++; }
static void mod_permission_set_id(const char*, const char*, int) { snap_edits++; }
static void mod_restart_id(const char*) { snap_edits++; }
#endif

static int run(int k) {
    fmods[0] = {"a", 1, 0}, fmods[1] = {"b", 0, 0}, fmods[2] = {"c", 1, 0};
    calls = 0, reload_at = 0, reloaded = 0;
    MkwVkHost h{};
    h.version = 35, h.mod_info = racing_mod_info, h.mod_edit = mod_edit, h.mods_changed = mods_changed,
    h.cheat_info = cheat_info, h.cheat_set = cheat_set;
#if HAVE_MODS_VIEW
    h.version = 46, h.mods_snapshot = mods_snapshot, h.mod_edit_id = mod_edit_id, h.mod_setting_set_id = mod_setting_set_id,
    h.mod_permission_set_id = mod_permission_set_id, h.mod_restart_id = mod_restart_id;
    mods_view_install(&h);
    view_mod_info = h.mod_info, view_mod_code = h.mod_code, view_mod_build = h.mod_build, view_mod_live = h.mod_live;
    view_mod_page = h.mod_page, view_mod_dependents = h.mod_dependents;
    h.mod_info = racing_view_info, h.mod_code = racing_view_code, h.mod_build = racing_view_build;
    h.mod_live = racing_view_live, h.mod_page = racing_view_page, h.mod_dependents = racing_view_dependents;
    publish();
    mods_view_frame();   /* (the frame begins: the renderer takes the newest) */
#endif
    host = &h;
    mods_go(MODS_PAGE, 1);   /* (b's page, its switch) */
    key(DOWN), key(UP);
    if (selected().kind != 'e' || selected().index != 1) {
        fprintf(stderr, "FAIL: the set-up: b's switch is not selected\n");
        return 1;
    }
    calls = 0;
    if (k == 0) reload();   /* (the reload before the press, after the frame began) */
    else reload_at = k;
    key(RIGHT);   /* (On, for the b the player sees) */
    int b = 0, c = 0;
    for (int i = 0; i < nmods; i++)
        if (!strcmp(fmods[i].name, "b")) b = fmods[i].on;
        else if (!strcmp(fmods[i].name, "c")) c = fmods[i].on;
    if (!b || !c) {
        fprintf(stderr, "FAIL: the reload %s: b %s, c %s (%d calls for a row in the press)\n",
                k ? ("after the renderer's call " + std::to_string(k) + " for a row").c_str() : "before the press",
                b ? "on" : "still off", c ? "on" : "off", calls);
        return 1;
    }
    return 0;
}

int main() {
    int failed = run(0), most = 0;
    {   /* (how many calls for a row the press makes with no reload: each is a place the game thread may cut in) */
        reload_at = -1;
        run(-1);
        most = calls;
    }
    for (int k = 1; k <= most + 1; k++) failed += run(k);
    printf("the Mods tab against a reload: %d places for it, %d wrong\n", most + 2, failed);
    if (most < 2) {   /* (the press reads its rows through what the race cuts into: else nothing raced it) */
        fprintf(stderr, "FAIL: the press made %d calls for a row the reload could cut in at\n", most);
        return 1;
    }
    return failed ? 1 : 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    view = ROOT / "gpu/vk/mods_view.cpp"
    have = "(*mods_snapshot)" in api and view.is_file()
    body = menu[menu.index("bool can_mods() {"):menu.index("/// The Mods tab's rows and help")]
    fixture = test_mods_menu.FIXTURE.replace("%BODY%", body)
    fixture = fixture[:fixture.index("int main() {")]
    head = "#define HAVE_MODS_VIEW %d\n#define SNAP_READING %d\n#include <memory>\n" % (
        have, "(*mods_snapshot)(int" in api) + ('#include "mods_view.h"\n' if have else "")
    with tempfile.TemporaryDirectory(prefix="mods-menu-race-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture.cpp").write_text(fixture + head + MAIN, encoding="utf-8")
        exe = tmp / "fixture"
        sources = [str(tmp / "fixture.cpp")] + ([str(view)] if have else [])
        subprocess.run([a.cxx, "-std=c++20", "-I", str(ROOT / "gpu/vk")] + sources + ["-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout + r.stderr, end="")
        if r.returncode:
            raise SystemExit("FAIL: the Mods tab acted on another mod than the one the player saw, the list reloaded meanwhile")
    print("PASS: the Mods tab's switch reaches the mod the player saw, wherever the game thread reloads the list")


if __name__ == "__main__":
    main()
