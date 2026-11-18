"""HOS_OOT_BOOT_SAVE: the title's script graph is changed to load the save, and only when it should be.

host/oot_title_graph.c points the title graph's save branch (the BoolSelector fed by SeqQueryIsExistSave, its "True"
child) at the Sequential that runs TitleToMainWithLoadSave.module. The check builds small graphs in the .ainb layout
the file describes (no game file: the shapes only) and compiles the change against them: the one link changes and no
other byte; a second run finds it done; a graph with no such selector, with two load sequences, of another version or
cut short anywhere is left alone. host/oot_boot_save.c is compiled with a fake of the game's side
(hos_oot_boot_save_write) against a temporary save tree: the slot it chooses (the newest, slot_NN, none, Master Quest's),
that only a whole read of the title's graph is changed, and that it carries the start (the Skip title row's presses
stand down) only while the change is made or to come. The host's other parts are checked in their source.

    python -I -B tests/test_boot_save.py [--cc gcc]
"""
import argparse
import os
import struct
import subprocess
import tempfile
import time
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"


def graph(nodes, version=0x408):
    """An .ainb with one command and these nodes: (kind, name, {link kind: [(target, link name)]}). The layout is the one
    host/oot_title_graph.c reads; the parts it does not read are zeros."""
    strings = bytearray(b"\0")
    offsets = {}

    def string(s):
        if s not in offsets:
            offsets[s] = len(strings)
            strings.extend(s.encode() + b"\0")
        return offsets[s]

    header_size, cmd_size, node_size = 0x74, 24, 60
    node_base = header_size + cmd_size
    body_base = node_base + node_size * len(nodes)
    bodies = bytearray()
    records = []   # (the record's offset in the file, (target, name offset))
    node_rows = bytearray()
    for kind, name, links in nodes:
        body_at = body_base + len(bodies)
        pairs, flat = [], []
        for k in range(10):
            ls = links.get(k, [])
            pairs.append((len(ls), len(flat)))
            flat.extend(ls)
        body = bytearray(0xa4 + 4 * len(flat) + 8 * len(flat))
        for k, (count, first) in enumerate(pairs):
            body[0x90 + 2 * k], body[0x91 + 2 * k] = count, first
        for j, (target, lname) in enumerate(flat):
            at = body_at + 0xa4 + 4 * len(flat) + 8 * j
            struct.pack_into("<I", body, 0xa4 + 4 * j, at)
            struct.pack_into("<II", body, 0xa4 + 4 * len(flat) + 8 * j, target, string(lname))
            records.append(at)
        bodies.extend(body)
        row = bytearray(node_size)
        struct.pack_into("<HH", row, 0, kind, len(node_rows) // node_size)
        struct.pack_into("<I", row, 8, string(name))
        struct.pack_into("<I", row, 20, body_at)
        node_rows.extend(row)
    string_base = body_base + len(bodies)
    head = bytearray(header_size)
    head[:4] = b"AIB "
    struct.pack_into("<IIII", head, 4, version, 0, 1, len(nodes))
    struct.pack_into("<I", head, 0x24, string_base)
    command = bytearray(cmd_size)
    struct.pack_into("<I", command, 0, string("Root"))
    return bytes(head + command + node_rows + bodies + strings)


SEL, SEQ, CLS = 7, 2, 0
EXIST, TITLE_WAIT, LOAD = "SeqQueryIsExistSave", "SeqExecuteWaitScreenButtonInput", "TitleToMainWithLoadSave.module"


def title_graph(*, fed=True, loads=1, true_kind=SEQ, trues=1, false=True, feeder=EXIST, selector=SEL, pad=0):
    children = [(2, "True")] * trues + ([(3, "False")] if false else [])
    nodes = [
        (CLS, feeder, {}),                                                    # 0
        (selector, "", {0: [(0, "Input")] if fed else [], 2: children}),     # 1
        (true_kind, "", {2: [(4, "")]}),                                      # 2: the title screen
        (SEQ, "", {}),                                                        # 3: the title with no save
        (CLS, TITLE_WAIT, {}),                                                # 4
    ]
    for _ in range(loads):
        nodes.append((SEQ, "", {2: [(len(nodes) + 1, "")]}))                  # the load's Sequential
        nodes.append((CLS, LOAD, {}))
    shifted = [(k, n, {kind: [(t + pad, ln) for t, ln in links] for kind, links in ls.items()}) for k, n, ls in nodes]
    return graph([(SEQ, "", {})] * pad + shifted)


HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "oot_title_graph.h"
#include "oot_boot_save.h"

const char *hos_user_dir = "";
void hos_log(const char *fmt, ...) { (void)fmt; }
static int writes, write_result = 1;
static unsigned written_slot = 99;
int hos_oot_boot_save_write(unsigned slot) { writes++, written_slot = slot; return write_result; }
static int title_opened;
int hos_oot_title_opened(void) { return title_opened; }
/* (host/oot_autoload.c is linked for hos_oot_newest_save: its other needs) */
static int64_t now_ns = 1000000000;
int64_t hos_now_ns(void) { return now_ns; }
int rx_option(int id, int otherwise) { (void)id; return otherwise; }
static int player;
int hos_oot_player_seen(void) { return player; }
void hos_hid_tap(const char *presses) { (void)presses; }

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); failures++; } } while (0)

static uint8_t *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "no %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(*n ? *n : 1);
    if (fread(d, 1, *n, f) != *n) exit(2);
    fclose(f);
    return d;
}

/* HOS_OOT_BOOT_SAVE for the next hos_oot_boot_save_reset (NULL: unset; Windows' putenv copies, glibc keeps the buffer) */
static void SET(const char *value) {
    static char e[64];
    snprintf(e, sizeof e, "HOS_OOT_BOOT_SAVE=%s", value ? value : "");
    putenv(e);
}

static uint32_t u32(const uint8_t *d, size_t at) { return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | (uint32_t)d[at + 3] << 24; }

/* argv: dir with the graphs, the save trees (newest slot_02; slot_07 newest; none), true_at */
int main(int argc, char **argv) {
    if (argc != 7) return 2;
    char path[1024], why[200];
    size_t n;
    const size_t true_at = (size_t)strtoul(argv[6], NULL, 0);

    /* the title's graph: the True link, and nothing else, goes to the load's Sequential (node 5) */
    snprintf(path, sizeof path, "%s/title.ainb", argv[1]);
    uint8_t *d = load(path, &n), *before = malloc(n);
    memcpy(before, d, n);
    CHECK(u32(d, true_at) == 2);
    uint32_t was = 99;
    CHECK(hos_oot_title_graph_patch(d, n, why, sizeof why, &was) == 1 && was == 2);
    CHECK(u32(d, true_at) == 5);
    size_t changed = 0;
    for (size_t i = 0; i < n; i++) changed += d[i] != before[i];
    CHECK(changed == 1);   /* (2 -> 5: one byte of the little-endian u32) */
    was = 99;
    CHECK(hos_oot_title_graph_patch(d, n, why, sizeof why, &was) == 2 && strstr(why, "already") && was == 99);

    /* undone: the bytes as they were; only on that graph with the change in it, and back to a Sequential */
    {
        uint8_t *u = malloc(n);
        memcpy(u, d, n);
        CHECK(!hos_oot_title_graph_unpatch(u, n, 4) && !memcmp(u, d, n));   /* (node 4 is no Sequential) */
        CHECK(!hos_oot_title_graph_unpatch(u, n, 5) && !memcmp(u, d, n));   /* (the load's own node) */
        CHECK(!hos_oot_title_graph_unpatch(u, n / 2, 2) && !memcmp(u, d, n));   /* (cut short) */
        CHECK(hos_oot_title_graph_unpatch(u, n, 2) == 1 && !memcmp(u, before, n));
        CHECK(!hos_oot_title_graph_unpatch(u, n, 2) && !memcmp(u, before, n));   /* (not changed: left alone) */
        u[0] = 'X';
        memcpy(u + 1, d + 1, n - 1);
        CHECK(!hos_oot_title_graph_unpatch(u, n, 2) && u[0] == 'X');   /* (no longer a graph) */
        free(u);
    }

    /* cut short anywhere: nothing read past the end (each copy is exactly that long), and either nothing changed or, when
       all the change reads is still there (a cut in the strings' unused tail), the same change as in the whole file. Cut
       before the True link's record, it is never made. */
    int made = 0;
    for (size_t cut = 0; cut < n; cut++) {
        uint8_t *part = malloc(cut ? cut : 1);
        memcpy(part, before, cut);
        const int r = hos_oot_title_graph_patch(part, cut, why, sizeof why, NULL);
        const int as_whole = !memcmp(part, d, cut), untouched = !memcmp(part, before, cut);
        if (r ? !as_whole : !untouched) { CHECK(r ? as_whole : untouched); fprintf(stderr, "  cut at %u\n", (unsigned)cut); }
        if (r && cut < true_at + 4) { CHECK(!r); fprintf(stderr, "  made, cut at %u\n", (unsigned)cut); }
        made += r;
        free(part);
    }
    CHECK(made < (int)n / 2);   /* (most cuts lose what it reads) */

    /* the graphs it must leave alone */
    static const char *const refused[] = {"unfed.ainb", "two_loads.ainb", "no_load.ainb", "version.ainb", "true_kind.ainb",
                                          "two_true.ainb", "no_false.ainb", "other_feeder.ainb", "not_selector.ainb"};
    for (size_t k = 0; k < sizeof refused / sizeof *refused; k++) {
        snprintf(path, sizeof path, "%s/%s", argv[1], refused[k]);
        size_t m;
        uint8_t *g = load(path, &m), *copy = malloc(m);
        memcpy(copy, g, m);
        const int r = hos_oot_title_graph_patch(g, m, why, sizeof why, NULL);
        if (r || memcmp(g, copy, m)) { CHECK(!r && !memcmp(g, copy, m)); fprintf(stderr, "  %s\n", refused[k]); }
        free(g), free(copy);
    }

    /* the slot: the newest, slot_NN when it is there, none, Master Quest's */
    CHECK(hos_oot_boot_save_slot(argv[2], "1") == 2);
    CHECK(hos_oot_boot_save_slot(argv[2], "slot_00") == 0);
    CHECK(hos_oot_boot_save_slot(argv[2], "slot_04") == -1);   /* (no save there) */
    CHECK(hos_oot_boot_save_slot(argv[2], "slot_4") == -1 && hos_oot_boot_save_slot(argv[2], "slot_001") == -1);
    {   /* (a slot with no caption.sav: the save list could not pick it) */
        char nocap[1024];
        snprintf(nocap, sizeof nocap, "%s/nocap", argv[5]);
        CHECK(hos_oot_boot_save_slot(nocap, "1") == -1 && hos_oot_boot_save_slot(nocap, "slot_00") == -1);
    }
    CHECK(hos_oot_boot_save_slot(argv[2], "2") == -1);
    CHECK(hos_oot_boot_save_slot(argv[2], "0") == -1 && hos_oot_boot_save_slot(argv[2], "off") == -1);
    CHECK(hos_oot_boot_save_slot(argv[2], "") == -1 && hos_oot_boot_save_slot(argv[2], NULL) == -1);
    CHECK(hos_oot_boot_save_slot(argv[3], "1") == -1);   /* (the newest is Master Quest's slot_07) */
    CHECK(hos_oot_boot_save_slot(argv[3], "slot_01") == 1);
    CHECK(hos_oot_boot_save_slot(argv[4], "1") == -1);   /* (no save yet) */

    /* off: nothing changed, the Skip title row is left to itself */
    hos_user_dir = argv[2];
    SET(NULL), hos_oot_boot_save_reset(), writes = 0;
    memcpy(d, before, n);
    hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", d, n, 0, n);
    CHECK(!memcmp(d, before, n) && !hos_oot_boot_save_tick() && !writes);
    CHECK(!strcmp(hos_oot_boot_save_state(), "off"));
    SET(NULL), hos_oot_boot_save_reset();
    CHECK(!strcmp(hos_oot_boot_save_state(), "off"));   /* (unset, asked before anything chose: off, never waiting) */

    /* on: it carries the start before the file is read, changes a whole read, then picks the slot once; the bridge's
       state says each step, and asking it chooses nothing (the user folder may not be known yet) */
    SET("1"), hos_oot_boot_save_reset(), writes = 0, write_result = 0;
    hos_user_dir = "";
    CHECK(!strcmp(hos_oot_boot_save_state(), "waiting"));
    hos_user_dir = argv[2];
    CHECK(hos_oot_boot_save_tick() == 1 && !writes);
    CHECK(!strcmp(hos_oot_boot_save_state(), "waiting"));
    CHECK(!hos_oot_boot_save_wants("rom:/Sequence/Title.module.ainb"));
    CHECK(hos_oot_boot_save_wants("rom:/Sequence/NormalTitle.module.ainb"));
    CHECK(hos_oot_boot_save_wants("ROM:\\Sequence\\NORMALTITLE.module.AINB"));   /* (any case, either separator) */
    CHECK(!hos_oot_boot_save_wants("rom:/Sequence/XNormalTitle.module.ainb") && !hos_oot_boot_save_wants(NULL));
    hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", d, n, 16, n);   /* (not from the start) */
    CHECK(!memcmp(d, before, n));
    hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", d, n, 0, n);
    CHECK(u32(d, true_at) == 5);
    CHECK(!strcmp(hos_oot_boot_save_state(), "picked"));
    uint8_t *copy2 = malloc(n);   /* (a second whole read before the pick: changed too, and put back too) */
    memcpy(copy2, before, n);
    hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", copy2, n, 0, n);
    CHECK(u32(copy2, true_at) == 5);
    CHECK(hos_oot_boot_save_tick() == 1 && writes == 0);   /* (the title's graph not started: no pick yet) */
    title_opened = 1;
    CHECK(hos_oot_boot_save_tick() == 1 && writes == 1);   /* (the game not ready: asked again) */
    CHECK(!strcmp(hos_oot_boot_save_state(), "picked"));
    write_result = 1;
    CHECK(hos_oot_boot_save_tick() == 1 && writes == 2 && written_slot == 2);
    CHECK(hos_oot_boot_save_tick() == 1 && writes == 2);   /* (once) */
    {   /* the title's graph read again later (Back to title): the title, not the save again */
        uint8_t *again = malloc(n);
        memcpy(again, before, n);
        hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", again, n, 0, n);
        CHECK(!memcmp(again, before, n));
        free(again);
    }
    CHECK(!strcmp(hos_oot_boot_save_state(), "loaded"));
    /* in play: the graph the game keeps is as it shipped again (a later title from it is the title), once */
    CHECK(u32(d, true_at) == 5);
    player = 1;
    CHECK(hos_oot_boot_save_tick() == 1 && !memcmp(d, before, n) && !memcmp(copy2, before, n));
    CHECK(hos_oot_boot_save_tick() == 1 && !memcmp(d, before, n) && writes == 2);
    player = 0, title_opened = 0;
    free(copy2);

    /* a file that came changed (a mod's): the start goes on, and nothing of it is "put back" (not ours) */
    SET("1"), hos_oot_boot_save_reset(), writes = 0, write_result = 1;
    {
        size_t pn;
        snprintf(path, sizeof path, "%s/title_pad.ainb", argv[1]);
        uint8_t *modded = load(path, &pn);
        CHECK(hos_oot_title_graph_patch(modded, pn, why, sizeof why, NULL) == 1);
        uint8_t *as_shipped = malloc(pn);
        memcpy(as_shipped, modded, pn);
        hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", modded, pn, 0, pn);
        title_opened = 1;
        CHECK(!strcmp(hos_oot_boot_save_state(), "picked") && hos_oot_boot_save_tick() == 1 && writes == 1);
        player = 1;
        CHECK(hos_oot_boot_save_tick() == 1 && !memcmp(modded, as_shipped, pn));   /* (not ours: never put back) */
        player = 0, title_opened = 0;
        free(modded), free(as_shipped);
    }

    /* more copies than it can put back: the fifth is left as it is */
    SET("1"), hos_oot_boot_save_reset(), writes = 0;
    {
        uint8_t *copies[5];
        for (int k = 0; k < 5; k++) {
            copies[k] = malloc(n);
            memcpy(copies[k], before, n);
            hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", copies[k], n, 0, n);
        }
        for (int k = 0; k < 4; k++) CHECK(u32(copies[k], true_at) == 5);
        CHECK(!memcmp(copies[4], before, n));
        for (int k = 0; k < 5; k++) free(copies[k]);
    }

    /* the pick never made (the game's records never ready): failed 90 s after the title's graph started, not before,
       and the time between the change and that start (a slow title's setup) is not counted */
    SET("1"), hos_oot_boot_save_reset(), writes = 0, write_result = 0;
    memcpy(d, before, n);
    hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", d, n, 0, n);
    CHECK(hos_oot_boot_save_tick() == 1);
    now_ns += 200000000000LL;
    CHECK(hos_oot_boot_save_tick() == 1 && !strcmp(hos_oot_boot_save_state(), "picked") && !writes);
    title_opened = 1;
    CHECK(hos_oot_boot_save_tick() == 1 && !strcmp(hos_oot_boot_save_state(), "picked"));
    now_ns += 89000000000LL;
    CHECK(hos_oot_boot_save_tick() == 1 && !strcmp(hos_oot_boot_save_state(), "picked"));
    now_ns += 2000000000LL;
    CHECK(hos_oot_boot_save_tick() == 1 && !strcmp(hos_oot_boot_save_state(), "failed"));
    write_result = 1, title_opened = 0;

    /* the graph never read (and the title never seen to start): refused 90 s after the game's first controller read */
    SET("1"), hos_oot_boot_save_reset(), writes = 0;
    CHECK(hos_oot_boot_save_tick() == 1);
    now_ns += 89000000000LL;
    CHECK(hos_oot_boot_save_tick() == 1 && !strcmp(hos_oot_boot_save_state(), "waiting"));
    now_ns += 2000000000LL;
    CHECK(hos_oot_boot_save_tick() == 0 && !strcmp(hos_oot_boot_save_state(), "refused") && !writes);

    /* the pick cannot be made: failed, and not asked again */
    SET("1"), hos_oot_boot_save_reset(), writes = 0, write_result = -1;
    memcpy(d, before, n);
    hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", d, n, 0, n);
    title_opened = 1;
    CHECK(hos_oot_boot_save_tick() == 1 && hos_oot_boot_save_tick() == 1 && writes == 1);
    CHECK(!strcmp(hos_oot_boot_save_state(), "failed"));
    write_result = 1, title_opened = 0;

    /* a read in parts is left as it is, and the Skip title row's presses go on */
    SET("1"), hos_oot_boot_save_reset(), writes = 0;
    memcpy(d, before, n);
    hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", d, n / 2, 0, n);
    CHECK(!memcmp(d, before, n) && hos_oot_boot_save_tick() == 0 && !writes);
    CHECK(!strcmp(hos_oot_boot_save_state(), "refused"));

    /* a graph it cannot change: the same */
    snprintf(path, sizeof path, "%s/unfed.ainb", argv[1]);
    size_t m;
    uint8_t *g = load(path, &m);
    SET("1"), hos_oot_boot_save_reset(), writes = 0;
    hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", g, m, 0, m);
    CHECK(hos_oot_boot_save_tick() == 0 && !writes);
    CHECK(!strcmp(hos_oot_boot_save_state(), "refused"));

    /* the title's graph started and its file was never changed (read some other way): refused, so a driver presses */
    SET("1"), hos_oot_boot_save_reset(), writes = 0;
    CHECK(hos_oot_boot_save_tick() == 1 && !strcmp(hos_oot_boot_save_state(), "waiting"));
    title_opened = 1;
    CHECK(hos_oot_boot_save_tick() == 0 && !writes && !strcmp(hos_oot_boot_save_state(), "refused"));
    CHECK(hos_oot_boot_save_tick() == 0);
    title_opened = 0;

    /* a slot that is not there: off */
    SET("slot_04"), hos_oot_boot_save_reset(), writes = 0;
    memcpy(d, before, n);
    hos_oot_boot_save_file("rom:/Sequence/NormalTitle.module.ainb", d, n, 0, n);
    CHECK(!memcmp(d, before, n) && hos_oot_boot_save_tick() == 0);
    CHECK(!strcmp(hos_oot_boot_save_state(), "off"));

    return failures ? 1 : 0;
}
"""


def check_source():
    fs = (HOST / "nn_fs.c").read_text(encoding="utf-8")
    read_at = fs[fs.index("static uint64_t read_at("):fs.index("HLE(_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm)")]
    if "hos_oot_boot_save_wants(fh->path)" not in read_at or "hos_oot_boot_save_file(fh->path, GP(buf), done, off" not in read_at:
        raise SystemExit("host/nn_fs.c: read_at does not hand the title's graph to hos_oot_boot_save_file")
    auto = (HOST / "oot_autoload.c").read_text(encoding="utf-8")
    body = auto[auto.index("void hos_oot_autoload_input(void) {"):]
    if body.find("hos_oot_boot_save_tick()") < 0 or body.find("hos_oot_boot_save_tick()") > body.find("hos_hid_tap("):
        raise SystemExit("host/oot_autoload.c: the Skip title row does not stand down for HOS_OOT_BOOT_SAVE first")
    main = (HOST / "hos_main.c").read_text(encoding="utf-8")
    gamedata = main[main.index("static int oot_gamedata_bool(Ctx *c, uint32_t hash, int *value) {"):]
    gamedata = gamedata[:gamedata.index("\n}\n")]
    if "oot_ctx_restore(c, &saved);" not in gamedata or "*c = saved;" in gamedata:
        raise SystemExit("host/hos_main.c: oot_gamedata_bool (asked at every controller read while the start waits) does not "
                         "keep the core scheduler's kick (oot_ctx_restore)")
    restore_fn = main[main.index("static void oot_ctx_restore(Ctx *c, const Ctx *saved) {"):]
    restore_fn = restore_fn[:restore_fn.index("\n}\n")]
    if "__atomic_store_n(&c->poll" not in restore_fn:
        raise SystemExit("host/hos_main.c: oot_ctx_restore no longer puts a pending kick back")
    write = main[main.index("int hos_oot_boot_save_write(unsigned slot) {"):]
    write = write[:write.index("\n}\n")]
    for token, what in (("0x3e302b4cu", "UI_Debug_IsOpenedTitle"), ("0x46926d32u", "CaptionData"),
                        ("0xd13d898bu", "SelectedSavePathIndex"), ("0x833cd490ULL", "CaptionMgr_Record"),
                        ("0x809d3eb0ULL", "the struct lookup"), ("0x809d39e0ULL", "the int setter"),
                        ("0x84e98e38ULL", "the caption manager"), ("0x84ea42a8ULL", "the blackboard"),
                        ("oot_ctx_restore(c, &saved);", "the registers put back, the scheduler's kick kept")):
        if token not in write:
            raise SystemExit(f"host/hos_main.c: hos_oot_boot_save_write lost {what} ({token})")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="boot-save-") as tmp:
        root = Path(tmp).resolve()
        graphs = root / "graphs"
        graphs.mkdir()
        title = title_graph()
        (graphs / "title.ainb").write_bytes(title)
        (graphs / "unfed.ainb").write_bytes(title_graph(fed=False))
        (graphs / "two_loads.ainb").write_bytes(title_graph(loads=2))
        (graphs / "no_load.ainb").write_bytes(title_graph(loads=0))
        (graphs / "true_kind.ainb").write_bytes(title_graph(true_kind=CLS))
        (graphs / "two_true.ainb").write_bytes(title_graph(trues=2))
        (graphs / "no_false.ainb").write_bytes(title_graph(false=False))
        (graphs / "other_feeder.ainb").write_bytes(title_graph(feeder="SeqQueryIsExistSaveX"))
        (graphs / "not_selector.ainb").write_bytes(title_graph(selector=SEQ))
        (graphs / "title_pad.ainb").write_bytes(title_graph(pad=1))
        (graphs / "version.ainb").write_bytes(title[:4] + struct.pack("<I", 0x407) + title[8:])
        # the True link's record: node 1's first child record (body + 0xa4 + 4 * links, then 8 bytes per link: input, True)
        body = struct.unpack_from("<I", title, 0x74 + 24 + 60 + 20)[0]
        true_at = body + 0xa4 + 4 * 3 + 8 * 1

        def tree(name, slots, caption=True):
            profile = root / name / "save" / ("0" * 32)
            for slot, age in slots:
                d = profile / slot
                d.mkdir(parents=True)
                (d / "progress.sav").write_bytes(b"save")
                if caption:
                    (d / "caption.sav").write_bytes(b"caption")
                when = time.time() - age
                os.utime(d / "progress.sav", (when, when))
            (root / name / "save").mkdir(parents=True, exist_ok=True)
            return root / name

        saves = tree("saves", (("slot_00", 30), ("slot_02", 5), ("slot_01", 60)))
        mq = tree("mq", (("slot_01", 30), ("slot_07", 5)))
        empty = tree("empty", ())
        tree("nocap", (("slot_00", 5),), caption=False)
        src, exe = root / "boot_save_test.c", root / "boot_save_test"
        src.write_text(HARNESS, encoding="utf-8")
        windows = os.name == "nt"
        extra = {"creationflags": subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS} if windows else {}
        build = subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                                "-D_DEFAULT_SOURCE", "-I", str(HOST), str(src), str(HOST / "oot_title_graph.c"),
                                str(HOST / "oot_boot_save.c"), str(HOST / "oot_autoload.c"), "-o", str(exe)], **extra)
        if build.returncode:
            raise SystemExit("the host did not compile: see the compiler's output above")
        run = subprocess.run([str(exe), str(graphs), str(saves), str(mq), str(empty), str(root), hex(true_at)],
                             capture_output=True, text=True, **extra)
        print(run.stdout, end="")
        print(run.stderr, end="")
        if run.returncode:
            raise SystemExit("the HOS_OOT_BOOT_SAVE check failed")
    print("PASS: HOS_OOT_BOOT_SAVE changes the title's save branch alone, for a save that is there, and only then")


if __name__ == "__main__":
    main()
