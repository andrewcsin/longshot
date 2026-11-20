"""Exercise the real host-present sampler and hint mailbox without a game.

python -I -B tests/test_frame_state.py --cxx clang++
"""

import argparse
import csv
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

STUBS = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "frame_state.h"
#ifdef _WIN32
#include <windows.h>
#else
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static void AcquireSRWLockExclusive(SRWLOCK *p) { assert(!(*p)++); }
static void ReleaseSRWLockExclusive(SRWLOCK *p) { assert(--(*p) == 0); }
typedef long LONG;
static void InterlockedIncrement(volatile LONG *n) { ++*n; }
#endif
typedef int nvn_tex;
static int insert_open, presents_called, ab_presents_called, clock_calls, log_calls;
static unsigned late_hints;
static int toggle_during_cut, option_calls;
static int64_t cut_width = 1;
static uint64_t screen_vtable;
static int64_t now;
static uint64_t *hos_guest_range(uint64_t addr, uint64_t len) {
    assert(len == sizeof screen_vtable);
    return addr == 0x200000 ? &screen_vtable : NULL;
}
static int64_t hos_now_ns(void) {
    if (++clock_calls % 2) return now - cut_width;
    if (late_hints) hos_frame_state_note(late_hints);
    return now;
}
static void hos_log(const char *line) { if (strstr(line, "could not create")) ++log_calls; }
static void hos_slow_frame_present(void) {}
static void hos_ab_present(void) { ++ab_presents_called; }
static void hos_ab_end(void) {}
static void hos_log_flush(void) {}
void hos_fs_wait_writes(void) {}
void hos_crash_clean_end(void) {}
static int option(int id) {
    assert(id == 1);
    return toggle_during_cut ? option_calls++ % 2 : insert_open;
}
static void wgr_nvn_present(const nvn_tex *t, const int crop[4]) {
    (void)t; (void)crop;
    assert(ab_presents_called == presents_called + 1);
    ++presents_called;
}
static struct { int (*option)(int); void (*nvn_present)(const nvn_tex *, const int *); }
    backend = {option, wgr_nvn_present}, *vk = &backend;
"""

EXERCISE = r"""
static void sample(int64_t at, int insert, unsigned flags) {
    now = at;
    insert_open = insert;
    if (flags) hos_frame_state_note(flags);
    rx_nvn_present(NULL, NULL);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "close") && hos_frame_state_enabled()) {
        for (int i = 0; i < 67; ++i) sample(100 + i * 10, 0, HOS_FRAME_PLAY);
        hos_close_finish();
        FILE *readback = fopen(getenv("HOS_FRAME_STATE_TRACE"), "rb");
        assert(readback);
        int lines = 0;
        for (int ch; (ch = fgetc(readback)) != EOF;) lines += ch == '\n';
        fclose(readback);
        if (lines != 68) {
            fprintf(stderr, "expected 67 rows before process exit, saw %d\n", lines - 1);
            return 1;
        }
        sample(1000, 0, HOS_FRAME_PLAY);
        hos_close_finish();
        assert(presents_called == 68 && ab_presents_called == 68);
        _Exit(0);  /* like the Windows stop worker: no implicit stdio flush */
    }
    if (argc > 1 && (!strcmp(argv[1], "close-before-first") || !strcmp(argv[1], "close"))) {
        hos_close_finish();
        sample(100, 0, HOS_FRAME_PLAY);
        _Exit(0);
    }
    if (argc > 1) {
        sample(100, 0, 0);
        assert(presents_called == 1 && clock_calls == 0 && log_calls == 1);
        return 0;
    }
    if (!hos_frame_state_enabled()) {
        note_game_menu(0x200000);
        sample(100, 1, 0);
        assert(presents_called == 1 && clock_calls == 0 && frame_state_evidence == 0);
        return 0;
    }

    sample(100, 0, HOS_FRAME_PLAY);
    sample(110, 0, HOS_FRAME_PLAY);
    sample(120, 1, HOS_FRAME_PLAY);
    sample(130, 1, HOS_FRAME_PLAY);
    screen_vtable = 0x84c0bc18;
    note_game_menu(0x200000);
    sample(140, 0, HOS_FRAME_PLAY);

    note_game_menu(0x200000);
    sample(145, 0, HOS_FRAME_PLAY);
    int first = 0, second = 0;
    hos_frame_state_decoder(&first, 1);
    screen_vtable = 0x84c07798;
    note_game_menu(0x200000);
    sample(150, 0, HOS_FRAME_PLAY | HOS_FRAME_MOVIE_TICK);
    sample(160, 0, HOS_FRAME_PLAY | HOS_FRAME_MOVIE_TICK);
    sample(170, 0, HOS_FRAME_MOVIE_TICK);
    sample(180, 0, HOS_FRAME_PLAY);  /* live decoder but no new playback evidence */
    hos_frame_state_decoder(&second, 1);
    hos_frame_state_decoder(&first, 0);
    sample(190, 0, HOS_FRAME_MOVIE_TICK);
    hos_frame_state_decoder(&second, 0);
    sample(200, 0, HOS_FRAME_PLAY);  /* stop cannot leak into gameplay */

    sample(210, 0, HOS_FRAME_PLAY);
    sample(220, 0, HOS_FRAME_PLAY);
    sample(230, 0, HOS_FRAME_PLAY | HOS_FRAME_LOADING);
    sample(240, 0, HOS_FRAME_LOADING);
    sample(250, 0, HOS_FRAME_PLAY | HOS_FRAME_UNVERIFIED);
    sample(260, 0, 0);
    sample(270, 0, HOS_FRAME_MOVIE_TICK | HOS_FRAME_PLAY);  /* no decoded output */
    sample(280, -1, HOS_FRAME_PLAY);
    sample(280, 0, HOS_FRAME_PLAY);  /* equal clock stamps have no interval */
    sample(290, 0, HOS_FRAME_PLAY);
    sample(300, 0, HOS_FRAME_PLAY);
    sample(295, 0, HOS_FRAME_PLAY);  /* clock reversal cannot move the duration anchor back */
    sample(310, 0, HOS_FRAME_PLAY);
    sample(320, 0, HOS_FRAME_PLAY);
    late_hints = HOS_FRAME_PLAY;
    sample(330, 0, 0);  /* producer posts after exchange, before the second clock read returns */
    late_hints = 0;
    sample(340, 0, 0);
    toggle_during_cut = 1;
    sample(350, 0, HOS_FRAME_PLAY);
    toggle_during_cut = 0;
    sample(360, 0, HOS_FRAME_PLAY);
    sample(370, 0, HOS_FRAME_PLAY);
    cut_width = 20;
    late_hints = HOS_FRAME_LOADING;
    sample(400, 0, HOS_FRAME_PLAY);  /* a long boundary cut must not inflate gameplay */
    cut_width = 1;
    late_hints = 0;
    sample(410, 0, HOS_FRAME_PLAY);
    assert(presents_called == 33 && clock_calls == 66 && frame_state_evidence == 0);
    return 0;
}
"""


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    args = parser.parse_args()
    backend = read("host/rx_backend.c")
    menu = read("host/oot_menu.c")
    if "static uint64_t frame_state_evidence;" not in backend:
        raise SystemExit("FAIL: host present has no opt-in frame-state sampler")
    close = block(read("host/hos_relaunch.c"), "void hos_close_finish(void) {")
    producer = between(backend, "static uint64_t frame_state_evidence;", "void rx_nvn_present(")
    present = block(backend, "void rx_nvn_present(")
    assert menu.count("note_game_menu(screen);") == 2, "the guest hook must feed Windows and Linux"
    video = read("host/nn_video.c")
    acquire = block(video, "static void dec_acquire(Ctx *c)")
    assert "if (ok && w > 0 && h > 0 && hos_frame_state_enabled())" in acquire
    for marker in ("static void dec_flush(", "static void dec_finalize("):
        assert "hos_frame_state_decoder(&d->frame_state_active, 0)" in block(video, marker)
    assert "hos_frame_state_note(HOS_FRAME_MOVIE_TICK)" in block(read("host/nn_vi.c"), "uint32_t hos_movie_frames(")
    assert "hos_frame_state_note(HOS_FRAME_LOADING)" in block(read("host/hos_main.c"), "void hos_oot_lift_player(")

    with tempfile.TemporaryDirectory(prefix="frame-state-") as tmp:
        root = Path(tmp)
        source = root / "frame_state_test.c"
        binary = root / ("frame_state_test.exe" if os.name == "nt" else "frame_state_test")
        trace = root / "state.csv"
        source.write_text("\n".join((STUBS, producer, present, close, block(menu, "static void note_game_menu("), EXERCISE)),
                          encoding="utf-8")
        subprocess.run([args.cxx, "-x", "c", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"),
                        str(source), "-o", str(binary)], check=True)
        env = dict(os.environ)
        env.pop("HOS_FRAME_STATE_TRACE", None)
        subprocess.run([str(binary)], env=env, check=True)
        assert not trace.exists()
        capture_env = dict(env, HOS_FRAME_STATE_TRACE=str(trace))
        subprocess.run([str(binary)], env=capture_env, check=True)
        with trace.open(newline="", encoding="utf-8") as stream:
            rows = list(csv.DictReader(stream))
        trace.write_bytes(b"preserve an existing capture")
        subprocess.run([str(binary), "occupied"], env=capture_env, check=True)
        assert trace.read_bytes() == b"preserve an existing capture"

        trace.unlink()
        subprocess.run([str(binary), "close"], env=capture_env, check=True)
        raw = trace.read_bytes()
        assert raw.endswith(b"\n"), "the final CSV row is incomplete"
        final = list(csv.reader(raw.decode("utf-8").splitlines()))
        assert all(len(row) == 10 for row in final), "a CSV row is incomplete"
        assert [int(row[0]) for row in final[1:]] == list(range(1, 68)), f"expected 67 rows at close, saw {len(final) - 1}"
        trace.unlink()
        subprocess.run([str(binary), "close-before-first"], env=capture_env, check=True)
        assert not trace.exists(), "a late present opened a trace after close"
        subprocess.run([str(binary), "close"], env=env, check=True)
        assert not trace.exists(), "capture off created a trace during close"

    assert len(rows) == 33
    expected = [
        ("gameplay", 0, "unknown"), ("gameplay", 10, "gameplay"),
        ("insert_menu", 10, "transition"), ("insert_menu", 10, "insert_menu"),
        ("game_menu", 10, "transition"), ("game_menu", 5, "game_menu"), ("game_menu", 5, "transition"),
        ("movie", 10, "transition"), ("movie", 10, "movie"),
        ("unknown", 10, "transition"), ("movie", 10, "transition"),
        ("unknown", 10, "transition"), ("gameplay", 10, "transition"), ("gameplay", 10, "gameplay"),
        ("loading", 10, "transition"), ("loading", 10, "loading"), ("unknown", 10, "transition"),
        ("unknown", 10, "unknown"), ("unknown", 10, "unknown"), ("unknown", 10, "unknown"),
        ("gameplay", 0, "unknown"), ("gameplay", 10, "gameplay"),
        ("gameplay", 10, "gameplay"), ("gameplay", 0, "unknown"),
        ("gameplay", 10, "transition"), ("gameplay", 10, "gameplay"),
        ("unknown", 10, "transition"), ("gameplay", 10, "transition"),
        ("transition", 10, "transition"), ("gameplay", 10, "transition"), ("gameplay", 10, "gameplay"),
        ("gameplay", 10, "gameplay"), ("loading", 10, "transition")
    ]
    # Stable time excludes the bracket. The long-bracket case above already has its exact expected value.
    expected = [(state, ns - 1, interval) if ns and state == interval and interval != "transition" and i != 31
                else (state, ns, interval)
                for i, (state, ns, interval) in enumerate(expected)]
    actual = [(row["frame_state"], int(row["interval_ns"]), row["interval_state"]) for row in rows]
    assert actual == expected, actual
    assert int(rows[6]["hints"]) & 0x24 == 0x24  # menu and decoded output survive the same sample
    assert [int(rows[i]["active_decoders"]) for i in (6, 9, 10, 11)] == [1, 1, 1, 0]
    assert all(int(r["entry_ns"]) - int(r["cut_begin_ns"]) == 1 for i, r in enumerate(rows) if i != 31)
    assert int(rows[31]["uncertain_ns"]) == 20
    assert int(rows[32]["uncertain_ns"]) == 0
    assert int(rows[28]["insert_open"]) == -1
    assert sum(ns for _, ns, state in actual if state == "gameplay") == 64
    print("PASS: host-present opt-in, 33 frame boundaries, and exclusive output creation")


if __name__ == "__main__":
    main()
