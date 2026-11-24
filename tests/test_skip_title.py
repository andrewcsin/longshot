"""The Gameplay menu's true Skip title screen row and its host-side state machine.

The proposal keeps the existing option key and host option id, but replaces synthetic
button input with a verified title-graph redirect plus direct save selection. The row
defaults to Off, and a failed save precheck turns a persisted On back Off.

    python -I -B tests/test_skip_title.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from menu_model_fixture import GAME_OPTION_ANSWER, game_row  # noqa: E402
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
MENU = ROOT / "gpu" / "vk" / "vk_menu.cpp"
HEADER = ROOT / "gpu" / "vk" / "vk_menu.h"
REPLAY = ROOT / "gpu" / "vk" / "vk_replay.cpp"
API = ROOT / "gpu" / "vk" / "vk_api.h"
GAME = ROOT / "game"
AUTOLOAD = GAME / "oot_autoload.c"
RUNTIME = GAME / "oot_autoload_runtime.c"
DOCS = ROOT / "docs" / "user" / "graphics-and-controls.md"

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "oot_autoload.h"
#include "oot_title_graph.h"
#include "game.h"

static int64_t fake_now_ns;
static int option, player, pick_result;
static int option_sets, picks, picked_slot, patches, unpatches, notices, restarts;
static const char *saves_root = "";

const char *hos_saves_root(void) { return saves_root; }
int64_t hos_now_ns(void) { return fake_now_ns; }
int rx_option(int id, int otherwise) {
    return id == HOS_OPT_SKIP_TITLE ? option : otherwise;
}
void rx_option_set(int id, int value) {
    if (id == HOS_OPT_SKIP_TITLE) option = value, option_sets++;
}
int hos_oot_player_seen(void) { return player; }
int hos_oot_autoload_pick(unsigned slot) {
    picks++;
    picked_slot = (int)slot;
    return pick_result;
}
void hos_oot_autoload_no_save(void) { notices++; }
void hos_oot_autoload_restart(void) { restarts++; }
void hos_log(const char *fmt, ...) { (void)fmt; }

int hos_oot_title_graph_patch(uint8_t *data, size_t size, char *why, size_t why_size,
                              uint32_t old_nodes[2]) {
    (void)size;
    patches++;
    if (data[0] == 0xff) {
        if (why && why_size) snprintf(why, why_size, "test graph refused");
        return 0;
    }
    if (data[1]) return 2;
    old_nodes[0] = 4;
    old_nodes[1] = 5;
    data[1] = 1;
    return 1;
}
int hos_oot_title_graph_unpatch(uint8_t *data, size_t size, const uint32_t old_nodes[2]) {
    (void)size;
    if (!data[1] || old_nodes[0] != 4 || old_nodes[1] != 5) return 0;
    data[1] = 0;
    unpatches++;
    return 1;
}

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); failures++; } } while (0)

static void at(int64_t ms) { fake_now_ns = ms * 1000000; }
static void fresh(void) {
    hos_oot_autoload_reset();
    player = pick_result = option_sets = picks = picked_slot = patches = unpatches = notices = restarts = 0;
}

int main(int argc, char **argv) {
    static const char *title = "romfs:/Sequence/NormalTitle.module.ainb";
    uint8_t graph_a[0x80] = {0}, graph_b[0x80] = {0}, refused[0x80] = {0};
    char path[260] = "";
    CHECK(argc == 3);
    if (argc != 3) return 2;

    CHECK(hos_oot_newest_save(argv[1], path, sizeof path) > 0);
    CHECK(strstr(path, "slot_123") != NULL);
    CHECK(hos_oot_newest_save(argv[2], path, sizeof path) == 0);

    /* Off means neither the graph nor the save-selection path is touched. */
    saves_root = argv[1];
    option = 0;
    fresh();
    game_autoload_file(title, graph_a, sizeof graph_a, sizeof graph_a);
    game_autoload_input();
    CHECK(patches == 0 && picks == 0 && graph_a[1] == 0);

    /* Only a whole NormalTitle read is eligible; every changed copy is retained. */
    option = 1;
    fresh();
    at(0);
    game_autoload_file("romfs:/Sequence/Other.module.ainb", graph_a, sizeof graph_a, sizeof graph_a);
    game_autoload_file(title, graph_a, sizeof graph_a - 1, sizeof graph_a);
    CHECK(patches == 0);
    game_autoload_file(title, graph_a, sizeof graph_a, sizeof graph_a);
    game_autoload_file(title, graph_b, sizeof graph_b, sizeof graph_b);
    CHECK(patches == 2 && graph_a[1] == 1 && graph_b[1] == 1);

    /* Selection waits until the title has initialized, then targets the newest slot. */
    pick_result = 0;
    at(10);
    game_autoload_input();
    CHECK(picks == 1 && picked_slot == 123);
    pick_result = 1;
    at(20);
    game_autoload_input();
    CHECK(picks == 2 && picked_slot == 123);

    /* Back to title remains usable, but the live title graph is left alone until gameplay has settled. */
    player = 1;
    at(100);
    game_autoload_input();
    CHECK(unpatches == 0 && graph_a[1] == 1 && graph_b[1] == 1);
    at(5099);
    game_autoload_input();
    CHECK(unpatches == 0);
    at(5100);
    game_autoload_input();
    CHECK(unpatches == 2 && graph_a[1] == 0 && graph_b[1] == 0);
    at(7000);
    game_autoload_input();
    CHECK(unpatches == 2);

    /* A progress file without its caption is not eligible: turn the persisted row Off and keep the normal title. */
    saves_root = argv[2];
    option = 1;
    fresh();
    at(0);
    game_autoload_file(title, graph_a, sizeof graph_a, sizeof graph_a);
    CHECK(option == 0 && option_sets == 1 && notices == 1 && patches == 0 && graph_a[1] == 0);
    game_autoload_input();
    CHECK(notices == 1);

    /* A save rejected by the game's live caption list cannot safely continue through the changed graph. */
    saves_root = argv[1];
    option = 1;
    fresh();
    memset(graph_a, 0, sizeof graph_a);
    at(0);
    game_autoload_file(title, graph_a, sizeof graph_a, sizeof graph_a);
    pick_result = -1;
    at(10);
    game_autoload_input();
    CHECK(option == 0 && option_sets == 1 && restarts == 1 && graph_a[1] == 1);
    at(20);
    game_autoload_input();
    CHECK(restarts == 1 && unpatches == 0);

    /* A slow start expires without changing a graph that appears afterward. */
    saves_root = argv[1];
    option = 1;
    fresh();
    memset(graph_a, 0, sizeof graph_a);
    at(0);
    game_autoload_input();
    at(120000);
    game_autoload_input();
    game_autoload_file(title, graph_a, sizeof graph_a, sizeof graph_a);
    CHECK(patches == 0 && picks == 0 && graph_a[1] == 0);

    /* A graph shape the verified rewriter refuses falls back to the normal title. */
    fresh();
    refused[0] = 0xff;
    at(0);
    game_autoload_file(title, refused, sizeof refused, sizeof refused);
    game_autoload_input();
    CHECK(patches == 1 && picks == 0 && unpatches == 0 && refused[1] == 0);

    return failures ? 1 : 0;
}
"""


def check_menu():
    menu = MENU.read_text(encoding="utf-8")
    header = HEADER.read_text(encoding="utf-8")
    api = API.read_text(encoding="utf-8")
    replay = REPLAY.read_text(encoding="utf-8")
    docs = DOCS.read_text(encoding="utf-8")
    runtime = RUNTIME.read_text(encoding="utf-8")
    row = game_row("skip_title_screen")
    if not row or (row["label"], row["tab"], row["kind"], row["option"], row["lo"], row["hi"], row.get("restart")) != (
            '"Skip title screen"', '"gameplay"', "GAME_MENU_TOGGLE", "HOS_OPT_SKIP_TITLE", "0", "1", "1"):
        raise SystemExit("game/menu/rows.c: the existing Skip title screen row was not retained")
    if row["default_value"] != "0" or "skip_title" in header:
        raise SystemExit("the game's single Skip title screen row must default to Off")
    options = (GAME / "options.h").read_text(encoding="utf-8")
    if "enum { HOS_OPT_DISCORD = 43, HOS_OPT_SKIP_TITLE = 44 };" not in options:
        raise SystemExit("game/options.h: the existing HOS_OPT_SKIP_TITLE id changed")
    if "enum { HOS_OPT_HDR_NATIVE = 40, HOS_OPT_HDR_PEAK, HOS_OPT_HDR_WHITE };" not in api:
        raise SystemExit("vk_api.h: the HDR option ids are not 40 to 42")
    rows_cpp = (ROOT / "gpu" / "vk" / "menu" / "game_rows.cpp").read_text(encoding="utf-8")
    if GAME_OPTION_ANSWER not in replay or "row_of[id]->kind == GAME_MENU_TOGGLE ? *v != 0" not in rows_cpp:
        raise SystemExit("vk_replay.cpp: the renderer does not answer the existing option id")
    renderer_menu = menu + "".join(p.read_text(encoding="utf-8") for p in sorted((ROOT / "gpu" / "vk" / "menu").glob("*.cpp")))
    if "HOS_OPT_SKIP_TITLE" in renderer_menu or "HOS_OPT_SKIP_TITLE" in header:
        raise SystemExit("the renderer should keep the game row's value by its id generically")
    setter = block(menu, "void menu_option_set(int id, int value) {")
    if not all(text in setter for text in ("menu_game_value(id)", "*game_value = next;", "save();")):
        raise SystemExit("the renderer does not persist the startup precheck turning the row Off")
    if "your most recent saved game directly at startup" not in row["help"] or "skipping the title screen and save selection" not in row["help"]:
        raise SystemExit("the menu help still describes the old automatic button prompting")
    if "Requires a compatible save" not in row["help"]:
        raise SystemExit("the menu help does not state the feature's save requirement")
    if "Skip title screen did not find a compatible saved game" not in runtime:
        raise SystemExit("the no-save fallback has no player notice")
    if "if (!c) return -1;" not in runtime or "slot >= 6" in runtime or "slot > 99" in runtime:
        raise SystemExit("direct selection still imposes an artificial slot-id range")
    if "CreateThread(NULL, 0, oot_autoload_no_save_thread" not in runtime:
        raise SystemExit("the no-save notice is not kept off the guest thread")
    if "Choose OK to restart Longshot" not in runtime:
        raise SystemExit("late-save recovery does not ask before restarting")
    if "CreateThread(NULL, 0, oot_autoload_restart_thread" not in runtime:
        raise SystemExit("the restart notice is not kept off the guest thread")
    restart_sequence = ("rx_close_asked();", "hos_relaunch_ask();", "hos_window_closed_exit();")
    relaunch = (ROOT / "host" / "hos_relaunch.c").read_text(encoding="utf-8")
    if "hos_restart_game();" not in runtime or not all(
            call in block(relaunch, "void hos_restart_game(void) {") for call in restart_sequence):
        raise SystemExit("late-save recovery does not use the graceful relaunch path")
    if "| | Skip title screen |" not in docs or "including autosaves" not in docs:
        raise SystemExit("the user documentation does not describe the replacement behavior")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    args = parser.parse_args()
    check_menu()
    with tempfile.TemporaryDirectory(prefix="skip-title-") as tmp:
        root = Path(tmp).resolve()
        profile = root / "user" / "save" / ("0" * 32)
        # The newest eligible timestamp wins regardless of slot number or suffix width. Non-numeric names are ignored.
        for slot, age, caption in (
            ("slot_00", 30, True),
            ("slot_01", 5, False),
            ("slot_02", 10, True),
            ("slot_07", 3, True),
            ("slot_7", 2, True),
            ("slot_123", 1, True),
            ("slot_latest", 0, True),
        ):
            directory = profile / slot
            directory.mkdir(parents=True)
            progress = directory / "progress.sav"
            progress.write_bytes(b"save")
            if caption:
                (directory / "caption.sav").write_bytes(b"caption")
            when = time.time() - age
            os.utime(progress, (when, when))
        empty_slot = root / "empty" / "user" / "save" / ("0" * 32) / "slot_00"
        empty_slot.mkdir(parents=True)
        (empty_slot / "progress.sav").write_bytes(b"save without caption")

        source = root / "skip_title_test.c"
        executable = root / ("skip_title_test.exe" if os.name == "nt" else "skip_title_test")
        source.write_text(HARNESS, encoding="utf-8")
        # Only the host services this test supplies, as in the other game/ checks.
        (root / "game_host.h").write_text(
            '#include <stdint.h>\nconst char *hos_saves_root(void);\nint64_t hos_now_ns(void);\n'
            'int rx_option(int, int);\nvoid rx_option_set(int, int);\nvoid hos_log(const char *, ...);\n',
            encoding="utf-8",
        )
        windows = os.name == "nt"
        flags = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if windows else 0
        extra = {"creationflags": flags} if windows else {}
        build = subprocess.run([
            args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
            "-I", str(root), "-I", str(GAME),
            str(source), str(AUTOLOAD), "-o", str(executable),
        ], **extra)
        if build.returncode:
            raise SystemExit("the true-title-skip host did not compile")
        run = subprocess.run(
            [str(executable), str(root / "user"), str(root / "empty" / "user")],
            capture_output=True, text=True, **extra,
        )
        print(run.stdout, end="")
        print(run.stderr, end="")
        if run.returncode:
            raise SystemExit("the true-title-skip host check failed")
    print("PASS: the existing row now drives direct title bypass and newest-save selection")


if __name__ == "__main__":
    main()
