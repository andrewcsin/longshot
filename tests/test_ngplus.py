"""New Game+ (host/oot_ngplus.c, docs/dev/reference/new-game-plus.md) without the game: the module compiled whole against a pretend game.

What it checks:
- ngplus_carry, the only names New Game+ may put in the pouch, holds no story item: nothing from gpu/vk/oot_cheat_items.h's
  Equipment, Masks or Quest sections, no ocarina, song, bottle, weapon, armour, stone, medallion or token;
- no flag can be written: NgOps has no Bool or Int writer, and the module and host/hos_main.c name none; hearts and
  rupees are got as the game's own heart containers and rupees, one an event;
- the saves are copied aside and the marker is written before the grant: when either fails, nothing is granted;
- a clear is recorded (a beaten file loaded with no record, and the ending's flag going up for one update), and the
  save the ending goes back to is no second clear; Record works on that save (Ganon's Castle's barriers cleared), and the next new
  file gets the safe-at-start part once: also after a restart (a new process), and never on a file that is not fresh;
- a deferred bag size is given only on its base item's 0-to-1 change, not when a file is loaded with the bag;
- the run's split at a dungeon's first entry only, its best kept at the clear; a record from before the splits still reads;
- values are clamped (rupees to the wallet given: 500 Adult's, 1000 Giant's; hearts to twenty, whole hearts);
- a missing user/ngplus.json grants nothing, and one that is not New Game+'s is left byte for byte and grants nothing;
- the row is a switch on the save: On backs the save up and makes it New Game+ for good (user/ngplus.json "locked"), and
  then Off changes nothing; a finished save is recorded and waits for a new file, any other gets the gear now, up to what
  it has; with no clear recorded and no finished save loaded, or no backup, the save is left as it is; with no file
  loaded it waits for one;
- New Game+ never turned on does nothing; the damage step follows the cycle and the difficulty row.

    python -I -B tests/test_ngplus.py [--cc gcc]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

SOURCE = (ROOT / "host/oot_ngplus.c").read_text(encoding="utf-8")
HEADER = (ROOT / "host/oot_ngplus.h").read_text(encoding="utf-8")
ITEMS = (ROOT / "gpu/vk/oot_cheat_items.h").read_text(encoding="utf-8")
MAIN = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")

STORY_WORDS = ("Ocarina", "Melody", "Medal", "Stone", "Token", "Bottle", "Weapon_", "Armor_", "Mask", "Sword", "Shield",
               "Hookshot", "Longshot", "Boomerang", "Hammer", "Arrow_Fire", "Arrow_Ice", "Arrow_Light", "DinFire",
               "FaroreWind", "NayruLove", "GlassTruth", "MagicBean", "Gauntlet", "Scale", "FairyBless", "Letter")


def story_items():
    """The pouch names of the item table's Equipment, Masks and Quest sections, and every ocarina"""
    out, section = set(), None
    for kind, a, b in re.findall(r'OOT_(SECTION|ITEM)\("([^"]*)"(?:, "([^"]*)")?', ITEMS):
        if kind == "SECTION":
            section = a
        elif section in ("Equipment", "Masks", "Quest") or "Ocarina" in b:
            out.add(b)
    assert len(out) > 40, "the item table's sections were not found"
    return out


def carried():
    table = block(SOURCE, "ngplus_carry[] = {", where="host/oot_ngplus.c")
    return re.findall(r'\{"(\w+)", NG_(AT_START|DEFERRED|FILL)\}', table)


HARNESS = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "oot_ngplus.h"
#include "../gpu/vk/vk_api.h"
#include "../gpu/vk/oot_ngplus.h"

static int opt[128], reported[16];
int rx_option(int id, int otherwise) {
    if (id == HOS_OPT_NGPLUS_ACTION) { int a = opt[id]; opt[id] = 0; return a; }
    return id >= 0 && id < 128 ? opt[id] : otherwise;
}
void rx_option_set(int id, int value) { if (id >= OOT_NGPLUS_CYCLE_ID && id <= OOT_NGPLUS_LOCKED_ID) reported[id - OOT_NGPLUS_CYCLE_ID] = value; }

/* the pretend game */
static struct { const char *name; int n; } pouch[32];
static int loaded = 1, max_life = 12, life = 12, rupees = 0, clear = 0, child = 1, adds = 0;
static int ending, barriers;
static const char *cur_map = "KokiriForest_Child";
static const char *path;
static int fail_save, fail_backup, backups;
static int find(const char *name) {
    for (int i = 0; i < 32; i++) if (pouch[i].name && !strcmp(pouch[i].name, name)) return i;
    return -1;
}
static void put(const char *name, int n) {
    int i = find(name);
    if (i < 0) for (i = 0; pouch[i].name; i++) {}
    pouch[i].name = name, pouch[i].n = n;
}
static int count(void *u, const char *name) { (void)u; if (!loaded) return -1; int i = find(name); return i < 0 ? 0 : pouch[i].n; }
static int add(void *u, const char *name, int delta) {
    (void)u; adds++;
    static const struct { const char *name; int value; } coins[] = {{"Obj_Rupee_Gold", 200}, {"Obj_Rupee_Purple", 50},
        {"Obj_Rupee_Red", 20}, {"Obj_Rupee_Blue", 5}, {"Obj_Rupee_Green", 1}};
    for (unsigned k = 0; k < 5; k++)
        if (!strcmp(name, coins[k].name)) { assert(delta == 1); rupees += coins[k].value; return 0; }   /* (a pickup) */
    if (!strcmp(name, "Obj_Heart_Container")) {   /* (as the game's pickup: one container a get, whatever the count) */
        assert(delta == 1);
        max_life += 4; life = max_life; return 0;
    }
    put(name, count(0, name) + delta); return 0;
}
static int get_int(void *u, uint32_t h, int *v) {
    (void)u;
    if (!loaded) return 0;
    if (h == 0xfbe01da1u) return *v = max_life, 1;
    if (h == 0x31ab5580u) return *v = life, 1;
    if (h == 0xa77921d7u) return *v = rupees, 1;
    return 0;
}
static int get_bool(void *u, uint32_t h, int *v) {
    (void)u;
    if (!loaded) return 0;
    if (h == 0xb4962feeu) return *v = clear, 1;
    if (h == 0xcea220d3u) return *v = child, 1;
    if (h == 0x04d31e64u) return *v = ending, 1;   /* Sequence_ToTitleFromGameClear: the ending, not saved */
    if (h == 0x36aadc2du) return *v = barriers, 1;   /* InsideGanonCastle_IsAllBarrierClear */
    return 0;
}
static long load(void *u, char *buf, size_t cap) {
    (void)u; FILE *f = fopen(path, "rb"); if (!f) return -1;
    long n = (long)fread(buf, 1, cap, f); fclose(f); return n;
}
static int save(void *u, const char *data, size_t n) {
    (void)u; if (fail_save) return 0;
    FILE *f = fopen(path, "wb"); if (!f) return 0;
    int ok = fwrite(data, 1, n, f) == n; fclose(f); return ok;
}
static void say(void *u, const char *line) { (void)u; puts(line); }
static int backup(void *u) { (void)u; backups++; return !fail_backup; }
static int map(void *u, char *buf, size_t cap) { (void)u; if (!loaded) return 0; snprintf(buf, cap, "%s", cur_map); return 1; }
static const NgOps ops = {0, count, add, get_int, get_bool, map, load, save, backup, say};
static int64_t now = 1000000000LL;
static void run(int ticks) { for (int i = 0; i < ticks; i++) now += 100000000LL, hos_ngplus_tick(&ops, now); }
static void new_file(void) {
    memset(pouch, 0, sizeof pouch);
    loaded = 1, max_life = life = 12, rupees = 0, clear = 0, child = 1, ending = 0, barriers = 0;
}
static void beaten_file(void) {
    new_file();
    clear = 1, child = 0, max_life = life = 74, rupees = 1000;
    put("Item_Wallet_Medium", 1), put("Item_Wallet_Large", 1), put("Weapon_Sword_Master", 1), put("Item_Ocarina_Time", 1);
    put("Item_BombBag_Small", 1), put("Item_BombBag_Large", 1), put("Item_Quiver_Small", 1), put("Item_Quiver_Medium", 1);
    put("Weapon_Range_Bow", 1), put("Item_BulletBag_Small", 1);
}
static char *slurp(void) {
    static char text[2048]; FILE *f = fopen(path, "rb"); if (!f) return NULL;
    size_t n = fread(text, 1, sizeof text - 1, f); fclose(f); text[n] = 0; return text;
}

int main(int argc, char **argv) {
    assert(argc == 3);
    path = argv[2];
    const int phase = atoi(argv[1]);
    opt[HOS_OPT_NGPLUS] = 1;
    if (phase == 0) {   /* no record: turning On on a new file is refused, nothing backed up or given; off: a beaten file records nothing */
        new_file(); run(20);
        assert(!adds && !slurp() && reported[0] == 0 && !backups && reported[8] == 0);
        assert(reported[4] == OOT_NGPLUS_RESULT_NO_CLEAR);
        opt[HOS_OPT_NGPLUS] = 0; beaten_file(); run(20);
        assert(!slurp() && !adds);
        assert(hos_ngplus_damage_step() == 1);
    } else if (phase == 1) {   /* On with a beaten file loaded: cycle 1 recorded, the save backed up and New Game+, nothing given */
        loaded = 0; run(10); assert(!backups && !slurp());   /* (no file loaded: it waits) */
        beaten_file(); loaded = 1; run(10);
        const char *t = slurp();
        assert(t && strstr(t, "\"cycle\":1,") && strstr(t, "\"granted\":0,") && strstr(t, "\"max_life\":74,"));
        assert(strstr(t, "\"locked\":1") && backups == 1 && reported[8] == 1 && reported[4] == OOT_NGPLUS_RESULT_LOCKED);
        assert(strstr(t, "\"wallet\":2,") && strstr(t, "\"rupees\":1000,") && strstr(t, "\"bomb_bag\":3,"));
        assert(strstr(t, "\"quiver\":2,") && strstr(t, "\"bullet_bag\":1,"));
        assert(!adds && reported[0] == 1 && reported[1] == 0);
        assert(hos_ngplus_damage_step() == 1);   /* (a beaten file is no New Game+ file) */
    } else if (phase == 2) {   /* a new file: the start grant, once */
        loaded = 0; run(10); new_file(); run(10);
        assert(backups == 1);   /* (the saves copied aside before the grant) */
        assert(count(0, "Item_Wallet_Large") == 1 && count(0, "Item_Wallet_Medium") == 0);
        assert(rupees == 1000 && max_life == 72 && life == 72);   /* (the Giant's Wallet holds 1000; 74 quarters: whole hearts, 18) */
        assert(count(0, "Weapon_Sword_Master") == 0 && count(0, "Item_BombBag_Large") == 0);   /* (nothing else) */
        assert(strstr(slurp(), "\"granted\":1,") && reported[1] == 1);
        const int before = adds; rupees = 0; max_life = 12; run(30);   /* (the marker stops a second grant) */
        assert(adds == before);
        assert(hos_ngplus_damage_step() == 2);   /* Auto: Double at New Game+ 1 */
        opt[HOS_OPT_NGPLUS_HERO] = 1; assert(hos_ngplus_damage_step() == 1);
        opt[HOS_OPT_NGPLUS_HERO] = 3; assert(hos_ngplus_damage_step() == 3);
        /* Off: no change, the save is New Game+ for good */
        opt[HOS_OPT_NGPLUS_HERO] = 0; opt[HOS_OPT_NGPLUS] = 0; run(10);
        assert(hos_ngplus_damage_step() == 2 && reported[8] == 1 && reported[1] == 1 && strstr(slurp(), "\"locked\":1"));
    } else if (phase == 3) {   /* after a restart: another new file is not granted again */
        new_file(); run(20);
        assert(!adds);
        /* the deferred bags: only on the base's 0-to-1 change */
        run(10); put("Item_BombBag_Small", 1); put("Item_Bomb", 5); run(10);
        assert(count(0, "Item_BombBag_Large") == 1 && count(0, "Item_BombBag_Medium") == 0 && count(0, "Item_Bomb") == 40);
        put("Weapon_Range_SlingShot", 1); put("Item_BulletBag_Small", 1); run(10);   /* (carried the story's size: nothing) */
        assert(count(0, "Item_BulletBag_Medium") == 0 && count(0, "Item_BulletBag_Large") == 0);
        int before = adds; run(30); assert(adds == before);
        /* a file loaded with the bow already: no change seen, nothing given */
        loaded = 0; run(10); new_file(); max_life = 40; put("Weapon_Range_Bow", 1); put("Item_Quiver_Small", 1); run(10);
        assert(count(0, "Item_Quiver_Medium") == 0);
        loaded = 0; run(10); new_file(); max_life = 40; run(10); put("Weapon_Range_Bow", 1); run(10);   /* (the bow first) */
        assert(count(0, "Item_Quiver_Medium") == 1 && count(0, "Item_Arrow_Normal") == 40);
        /* another file loaded straight after (Link not updated between): its bow is no change */
        new_file(); max_life = 40; run(10); now += 5000000000LL; put("Item_Quiver_Small", 1); put("Weapon_Range_Bow", 1);
        put("Item_Quiver_Medium", 0); before = adds; run(10);
        assert(adds == before && count(0, "Item_Quiver_Medium") == 0);
        /* the run's splits: Dodongo's Cavern at its first entry only (a room of it, "_..." after its name, is the same) */
        cur_map = "DodongoCavernX"; run(10); assert(reported[5] == 0);   /* (another map whose name only starts the same) */
        cur_map = "DodongoCavern_Room2"; run(10);
        assert(reported[5] == 2 && reported[6] > 0);
        const int first = reported[6];
        cur_map = "KokiriForest_Child"; run(30); cur_map = "DodongoCavern"; run(30);
        assert(reported[6] == first && strstr(slurp(), "\"splits\":[0,"));
        /* the ending on the New Game+ file (its flag up for one update only): cycle 2, its time the best */
        run(50);
        reported[0] = -99; while (reported[0] == -99) run(1);   /* (a twice-a-second check just ran: the next update is not one) */
        ending = 1; now += 10000000LL; hos_ngplus_tick(&ops, now); ending = 0; run(10);
        const char *t = slurp();
        assert(strstr(t, "\"cycle\":2,") && strstr(t, "\"granted\":1,") && !strstr(t, "\"best_ns\":0,") && strstr(t, "\"run_ns\":0,"));
        char want[64]; snprintf(want, sizeof want, "\"best_splits\":[0,%d,0,", first);
        assert(strstr(t, want) && strstr(t, "\"splits\":[0,0,0,0,0,0,0,0,0,0,0,0]"));   /* (the best kept, the run's cleared) */
        assert(reported[3] > 0);
        /* the game goes back to the save before the final battle: that is no second clear */
        loaded = 0; now += 5000000000LL; run(10); new_file(); child = 0; max_life = 60; barriers = 1; run(30);
        assert(strstr(slurp(), "\"cycle\":2,"));
    } else if (phase == 4) {   /* New Game+ 2: Quadruple; a file that is not fresh gets nothing */
        new_file(); rupees = 3; run(20);
        assert(!adds);
        new_file(); put("Weapon_Sword_Kokiri", 1); run(20);
        assert(!adds);
        new_file(); child = 0; run(20);
        assert(!adds);
        new_file(); run(20);
        assert(adds && hos_ngplus_damage_step() == 3);
        /* Record on a file that has not seen the credits */
        opt[HOS_OPT_NGPLUS_ACTION] = 1; run(1);
        assert(reported[4] == OOT_NGPLUS_RESULT_NOT_CLEARED);
        /* Record on the save the ending goes back to (the barriers cleared, the game not): recorded */
        new_file(); child = 0; max_life = 80; barriers = 1; run(20);
        opt[HOS_OPT_NGPLUS_ACTION] = 1; run(1);
        assert(reported[4] == OOT_NGPLUS_RESULT_RECORDED && strstr(slurp(), "\"max_life\":80,"));
    } else if (phase == 5) {   /* a file that is not New Game+'s: left alone, nothing granted or recorded */
        const char *before = slurp(); char kept[2048]; strcpy(kept, before);
        new_file(); run(20); beaten_file(); run(20);
        opt[HOS_OPT_NGPLUS_ACTION] = 1; run(1);
        assert(!adds && !strcmp(slurp(), kept) && reported[0] == -1);
        assert(reported[4] == OOT_NGPLUS_RESULT_UNREADABLE);
    } else if (phase == 6) {   /* clamping: rupees to the wallet given, hearts to twenty */
        new_file(); run(20);
        assert(count(0, "Item_Wallet_Medium") == 1 && rupees == 500 && max_life == 80 && life == 80);
    } else if (phase == 8) {   /* the saves cannot be copied aside: no marker, no grant */
        char kept[2048]; strcpy(kept, slurp());
        fail_backup = 1; new_file(); run(20);
        assert(!adds && max_life == 12 && backups == 1 && !strcmp(slurp(), kept));   /* (tried once: not again at every check) */
    } else if (phase == 9) {   /* On with a file in play, not new: the record's gear up to what it has, now; nothing taken */
        char kept[2048]; strcpy(kept, slurp());
        loaded = 0; run(20); assert(!backups && !strcmp(slurp(), kept));   /* (no file loaded: it waits) */
        new_file(); max_life = life = 40; rupees = 300; put("Item_Wallet_Medium", 1); put("Weapon_Sword_Kokiri", 1); run(20);
        assert(backups == 1 && reported[8] == 1 && reported[4] == OOT_NGPLUS_RESULT_LOCKED);
        assert(count(0, "Item_Wallet_Large") == 1 && rupees == 1000 && max_life == 80);
        assert(count(0, "Weapon_Sword_Kokiri") == 1 && count(0, "Item_Wallet_Medium") == 1);
        const char *t = slurp();
        assert(strstr(t, "\"granted\":1,") && strstr(t, "\"locked\":1"));
        const int before = adds; run(30); assert(adds == before && backups == 1);   /* (once) */
        opt[HOS_OPT_NGPLUS] = 0; run(10); opt[HOS_OPT_NGPLUS] = 1; run(10);   /* (Off and On again: nothing more) */
        assert(adds == before && backups == 1 && hos_ngplus_damage_step() == 2);
    } else if (phase == 10) {   /* On at the save before the final battle (the barriers cleared): recorded, no gear given */
        new_file(); child = 0; max_life = life = 60; barriers = 1; run(20);
        assert(!adds && backups == 1 && reported[8] == 1 && strstr(slurp(), "\"cycle\":1,") && strstr(slurp(), "\"granted\":0,"));
        loaded = 0; now += 5000000000LL; run(10); new_file(); run(20);   /* (then a new game: the grant) */
        assert(max_life == 60 && backups == 2 && strstr(slurp(), "\"granted\":1,"));
    } else if (phase == 7) {   /* the marker cannot be written: no grant at all */
        fail_save = 1; new_file(); run(20);
        assert(!adds && max_life == 12);
    }
    printf("phase %d: ok\n", phase);
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()

    names = carried()
    assert names, "ngplus_carry not found"
    story = story_items()
    for name, when in names:
        assert name not in story, "%s is a story item: never carried" % name
        assert not any(w in name for w in STORY_WORDS), "%s looks like a story item: never carried" % name
    assert {n for n, w in names if w == "AT_START"} == {"Item_Wallet_Medium", "Item_Wallet_Large", "Obj_Heart_Container",
                                                      "Obj_Rupee_Gold", "Obj_Rupee_Purple", "Obj_Rupee_Red", "Obj_Rupee_Blue",
                                                      "Obj_Rupee_Green"}
    assert '#define NG_HEART_CONTAINER "Obj_Heart_Container"' in SOURCE
    assert {n for n, w in names if w == "FILL"} == {"Item_Bomb", "Item_Arrow_Normal", "Item_DekuSeed"}
    # Every pouch change goes through ng_give, which looks the name up in the list.
    assert SOURCE.count("o->pouch_add(") == 1 and "o->pouch_add(" in block(SOURCE, "static int ng_give(", where="host/oot_ngplus.c")
    # No Bool or event flag writer reaches the module.
    ops = block(HEADER, "typedef struct NgOps {", where="host/oot_ngplus.h")
    assert "set_bool" not in ops and "set_bool" not in SOURCE and "event" not in ops.replace("item event", "")
    # No Int writer either: everything given is got through the item event (the Ints were copies, checked in the game)
    assert "set_int" not in ops and "set_int" not in SOURCE and "oot_gamedata_set_int" not in MAIN
    glue = block(MAIN, "static void oot_ngplus(Ctx *c) {", where="host/hos_main.c")
    assert "set_bool" not in glue
    # The menu: On asks first (the warning), Off does nothing once the save is New Game+, and the row follows the game side
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    set_row = block(menu, "void set_row(Row& r, int v, int dir, bool keep = true) {", where="gpu/vk/vk_menu.cpp")
    assert "if (r.value == &opts.ngplus && !opts.ngplus && v > 0 && !ngplus_is_locked()) {" in set_row \
        and "debug_warning = ngplus_warning = true;" in set_row, "New Game+'s On does not ask first"
    module = (ROOT / "gpu/vk/menu/ngplus.cpp").read_text(encoding="utf-8")
    assert ".locked = [] { return ngplus_is_locked() ?" in module, "New Game+'s Off is not refused once the save is New Game+"
    assert "if (r.setting && r.value == value && r.setting->locked && r.setting->locked()) return true;" in menu \
        and "if (row_fixed(r.value)) return;" in set_row, "a module's locked row can still be changed"
    assert "\"Make this save New Game+?\"" in menu and "This can't be undone." in menu, "no warning before New Game+'s On"
    sync = block(menu, "void ngplus_sync() {", where="gpu/vk/vk_menu.cpp")
    assert "opts.ngplus = locked" in sync and "ngplus_sync();" in block(menu, "void menu_tick() {", where="gpu/vk/vk_menu.cpp")

    with tempfile.TemporaryDirectory(prefix="ngplus-") as temporary:
        tmp = Path(temporary)
        src = tmp / "harness.c"
        exe = tmp / "harness.exe"
        src.write_text(HARNESS, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1", "-I", str(ROOT / "host"),
                        "-iquote", str(ROOT / "host"), str(src), str(ROOT / "host/oot_ngplus.c"), "-o", str(exe)], check=True)
        record = tmp / "ngplus.json"

        def phase(n):
            out = subprocess.run([str(exe), str(n), str(record)], capture_output=True, text=True)
            assert out.returncode == 0, "phase %d failed:\n%s%s" % (n, out.stdout, out.stderr)
            print(out.stdout.strip().splitlines()[-1])

        for n in range(5):
            phase(n)
        record.write_text('{"version":1,"cycle":"one"}\n', encoding="utf-8")
        phase(5)
        record.write_text("garbage", encoding="utf-8")
        phase(5)
        record.write_text('{"version":1,"cycle":3,"granted":2,"max_life":200,"wallet":1,"rupees":450,"bomb_bag":0,'
                          '"quiver":0,"bullet_bag":0,"run_ns":0,"best_ns":0}', encoding="utf-8")
        phase(5)   # (max_life out of range: not a record)
        record.write_text('{"version":1,"cycle":3,"granted":2,"max_life":80,"wallet":1,"rupees":900,"bomb_bag":0,'
                          '"quiver":0,"bullet_bag":0,"run_ns":0,"best_ns":0}', encoding="utf-8")
        record.write_text('{"version":1,"cycle":3,"granted":2,"max_life":80,"wallet":1,"rupees":900,"bomb_bag":0,'
                          '"quiver":0,"bullet_bag":0,"run_ns":0,"best_ns":0,"splits":[1,2]}', encoding="utf-8")
        phase(5)   # (splits of the wrong length: not a record)
        record.write_text('{"version":1,"cycle":3,"granted":2,"max_life":80,"wallet":1,"rupees":900,"bomb_bag":0,'
                          '"quiver":0,"bullet_bag":0,"run_ns":0,"best_ns":0}', encoding="utf-8")
        phase(6)
        record.write_text('{"version":1,"cycle":1,"granted":0,"max_life":80,"wallet":2,"rupees":450,"bomb_bag":0,'
                          '"quiver":0,"bullet_bag":0,"run_ns":0,"best_ns":0}', encoding="utf-8")
        phase(7)
        phase(8)
        record.write_text('{"version":1,"cycle":1,"granted":0,"max_life":80,"wallet":2,"rupees":1000,"bomb_bag":0,'
                          '"quiver":0,"bullet_bag":0,"run_ns":0,"best_ns":0}', encoding="utf-8")
        phase(9)
        record.unlink()
        phase(10)
    print("PASS: New Game+ carries no story item, writes no flag, grants once, defers bags, clamps, leaves a foreign file alone, "
          "and once On for a save (backed up first) stays On")


if __name__ == "__main__":
    main()
