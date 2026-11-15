"""Offline #587 integration: real HID routing/queues plus real autoload, synthetic save only.

Reuse the existing input fixture/extractor (including its Walk helpers), not a second
copy of that extraction. Device APIs, clock, options and player callback are spies.
Run each case in a fresh process; no game, desktop, network or human save is read.
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ['--cc', 'gcc']
CASES = ('manual-before', 'same-poll', 'held-pulse', 'pad', 'pad-stick', 'pad-stick-small',
         'background-pad', 'background-off', 'background-key', 'keyboard-stick',
         'mouse-button', 'mouse-motion', 'held-menu', 'held-off', 'held-player', 'script-host', 'bridge', 'exclusive', 'reset', 'no-save',
         'option-off', 'player-seen', 'timeout', 'timeout-pulse', 'mixed-pending', 'menu-pause', 'menu-pad')

MAIN = r'''
#include "oot_autoload.h"
int main(int argc, char **argv) {
    CHECK(argc == 3);
    const char *name = argv[1]; hos_user_dir = argv[2];
    const int before = !strcmp(name, "manual-before");
    const int same = !strcmp(name, "same-poll");
    const int heldmenu = !strcmp(name, "held-menu");
    const int heldoff = !strcmp(name, "held-off");
    const int heldplayer = !strcmp(name, "held-player");
    const int motion = !strcmp(name, "mouse-motion");
    const int held = !strcmp(name, "held-pulse");
    const int pad = !strcmp(name, "pad");
    const int small = !strcmp(name, "pad-stick-small");
    const int axis = !strcmp(name, "pad-stick") || small;
    const int back = !strcmp(name, "background-pad");
    const int backoff = !strcmp(name, "background-off");
    const int backkey = !strcmp(name, "background-key");
    const int keys = !strcmp(name, "keyboard-stick");
    const int mouse = !strcmp(name, "mouse-button");
    const int script = !strcmp(name, "script-host");
    const int bridge = !strcmp(name, "bridge");
    const int exclusive = !strcmp(name, "exclusive");
    const int reset = !strcmp(name, "reset");
    const int empty = !strcmp(name, "no-save");
    const int off = !strcmp(name, "option-off");
    const int player = !strcmp(name, "player-seen");
    const int timeoutpulse = !strcmp(name, "timeout-pulse");
    const int mixed = !strcmp(name, "mixed-pending");
    const int timeout = !strcmp(name, "timeout");
    const int menu = !strcmp(name, "menu-pause");
    const int menupad = !strcmp(name, "menu-pad");
    const int cancel = before || same || held || pad || axis || back || keys || mouse || motion || reset;
    uint64_t b; int32_t st[4];
    front = controls_case = 1;
    read_input(&b, st); CHECK(b == 0);
    const int64_t origin = now_ns;
    if (mouse) {
        now_ns += 19000000000LL; mouse_capture = 1;
        read_input(&b, st); CHECK(b == 0); /* arm capture before pressing */
    }
    now_ns = origin + (before || reset ? 15000000000LL : 20000000000LL);
    if (held || heldmenu || heldoff || heldplayer) {
        read_input(&b, st); CHECK(b == (1ULL << B_A));
        now_ns += 1000000;
    }
    if (timeoutpulse) {
        now_ns = origin + 119999000000LL; read_input(&b, st); CHECK(b == (1ULL << B_A));
        now_ns += 1000000;
    }
    if (mixed) {
        hos_hid_tap("0:A/500");
        CHECK(parse_presses("0:Y/500", script_elapsed_ms(now_ns), 1) == 1);
        held_keys['P'] = 1;
    }
    if (before || same || held || reset) held_keys['P'] = 1;
    if (pad || back || backoff || menupad) physical_buttons = 1ULL << B_X;
    if (axis) physical_axis = small ? 1 : 16000;
    if (back || backoff || backkey) front = 0;
    if (back || backkey) menu_background = 1;
    if (backkey || exclusive) held_keys['P'] = 1;
    if (keys) held_keys['W'] = 1;
    if (mouse) mouse_capture = 1, held_keys[VK_LBUTTON] = 1;
    if (motion) mouse_capture = 1, mouse_motion = 16000;
    if (heldmenu) menu_open = 1;
    if (heldoff) skip_option = 0;
    if (heldplayer) player_seen = 1;
    if (script) hos_hid_tap("0:Y/500");
    if (bridge) bridge_active = 1, bridge_buttons = 1ULL << B_Y;
    if (off) skip_option = 0;
    if (player) player_seen = 1;
    if (timeout) now_ns = origin + 120000000000LL;
    if (menu || menupad) menu_open = 1;
    read_input(&b, st);
    if (mixed) CHECK(b == ((1ULL << B_A) | (1ULL << B_X) | (1ULL << B_Y)));
    if (cancel) CHECK(!(b & (1ULL << B_A)));
    if (same || held || before || reset || pad || back || mouse) CHECK(b & (1ULL << B_X));
    if (keys) CHECK(st[1] == 32767);
    if (axis) CHECK(st[0] == (small ? 1 : 16000));
    if (script) CHECK(b == ((1ULL << B_A) | (1ULL << B_X) | (1ULL << B_Y)));
    if (bridge) CHECK(b == ((1ULL << B_A) | (1ULL << B_Y)));
    if (backoff || backkey || exclusive) CHECK(b & (1ULL << B_A));
    if (empty || off || player || timeout || timeoutpulse || menu || menupad || heldmenu || heldoff || heldplayer) CHECK(!(b & (1ULL << B_A)));
    memset(held_keys, 0, sizeof held_keys); physical_buttons = 0; physical_axis = 0;
    mouse_capture = mouse_motion = 0; bridge_active = 0; bridge_buttons = 0;
    if (now_ns < origin + 20001000000LL) now_ns = origin + 20001000000LL;
    read_input(&b, st);
    if (cancel || empty || off || player || menu || menupad || timeout) CHECK(!(b & (1ULL << B_A)));
    if (mixed) {
        now_ns = origin + 22000000000LL; read_input(&b, st); CHECK(b == 0);
    }
    if (cancel) {
        /* Cancellation owns neither pending host taps nor parsed/live script presses. */
        hos_hid_tap("0:Y/500");
        CHECK(parse_presses("0:X/500", script_elapsed_ms(now_ns), 1) == 1);
        read_input(&b, st); CHECK(b == ((1ULL << B_X) | (1ULL << B_Y)));
        now_ns += 501000000; read_input(&b, st); CHECK(b == 0);
        now_ns = origin + 24000000000LL; read_input(&b, st); CHECK(b == 0);
    }
    if (reset) {
        hos_oot_autoload_reset(); read_input(&b, st); CHECK(b == 0);
        now_ns += 20000000000LL; read_input(&b, st); CHECK(b == (1ULL << B_A));
    }
    if (script || bridge || exclusive || backkey || backoff) {
        now_ns = origin + 22000000000LL; read_input(&b, st); CHECK(b == (1ULL << B_A));
        now_ns += 199000000; read_input(&b, st); CHECK(b == (1ULL << B_A));
        now_ns += 1000000; read_input(&b, st); CHECK(b == 0);
    }
    if (menu || menupad) {
        menu_open = 0; now_ns = origin + 22000000000LL;
        read_input(&b, st); CHECK(b == (1ULL << B_A));
    }
    printf("PASS: autoload takeover %s\n", name);
    return 0;
}
'''


def replace_once(text, old, new):
    assert text.count(old) == 1, old
    return text.replace(old, new, 1)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--cc', default='gcc')
    p.add_argument('--case', choices=CASES)
    a = p.parse_args()
    # Reuse the maintained extraction, without importing/executing its test main.
    text = (ROOT / 'tests/test_input_background.py').read_text()
    text = replace_once(text, 'void hos_oot_autoload_input(void) {}', '')
    text = replace_once(text, '    for name in ("STATE_SIZE"',
                        '    constants += block(api, "enum { HOS_OPT_HDR_NATIVE") + ";\\n"\n    for name in ("STATE_SIZE"')
    hid = (ROOT / 'host/nn_hid.c').read_text()
    taps = ('static int64_t script_elapsed_ms(int64_t now);\n'
            'static int parse_presses(const char *s, int64_t base_ms, int live);\n' +
            hid[hid.index('static SRWLOCK tap_lock ='):hid.index('/* a stick from the host')] +
            '\n' + extract_block(hid, 'static void host_taps(void) {'))
    text = replace_once(text, 'static void host_taps(void) {}', taps)
    text = replace_once(text, 'str(ROOT / "tests/input_background_test.c"), "-o", str(exe)',
                        '"-Wno-unused-function", "-I" + str(ROOT / "host"), str(fixture), str(ROOT / "host/oot_autoload.c"), "-o", str(exe)')
    start = text.index('        for case in ((a.case,)')
    end = text.index('        assert folder.parent', start)
    text = text[:start] + '''        for case in selected:
            case_env = dict(env)
            if case == "script-host": case_env["HOS_INPUT_SCRIPT"] = "20:X/500"
            if case == "exclusive":
                case_env["HOS_INPUT_SCRIPT"] = "20:Y/500"
                case_env["HOS_INPUT_EXCLUSIVE"] = "1"
            run([str(exe), case, str(empty if case == "no-save" else user)], case_env)
''' + text[end:]
    fixture_text = (ROOT / 'tests/input_background_test.c').read_text()
    fixture_text = replace_once(fixture_text, 'static void ReleaseSRWLockShared(SRWLOCK *p) { (void)p; }',
                               'static void ReleaseSRWLockShared(SRWLOCK *p) { (void)p; }\n'
                               'static void AcquireSRWLockExclusive(SRWLOCK *p) { (void)p; }\n'
                               'static void ReleaseSRWLockExclusive(SRWLOCK *p) { (void)p; }')
    fixture_text = replace_once(fixture_text, 'static int controls_case,', 'static int skip_option = 1, player_seen, mouse_capture, mouse_motion, physical_axis;\nstatic int controls_case,')
    fixture_text = replace_once(fixture_text, '    return id == HOS_OPT_HOLD_TOGGLE',
                               '    if (id == HOS_OPT_SKIP_TITLE) return skip_option;\n    return id == HOS_OPT_HOLD_TOGGLE')
    fixture_text = replace_once(fixture_text, '*buttons |= physical_buttons; return;', '*buttons |= physical_buttons; stick[0] = physical_axis; return;')
    fixture_text = replace_once(fixture_text, 'mouse_queries++; return 0;', 'mouse_queries++; *x = mouse_motion; return mouse_capture;')
    fixture_text = replace_once(fixture_text, "key_bind[B_X][0] = 'P';", "key_bind[B_X][0] = mouse_capture ? VK_LBUTTON : 'P';")
    fixture_text = replace_once(fixture_text, '#include "input_actual.inc"',
                               'const char *hos_user_dir;\nint hos_oot_player_seen(void) { return player_seen; }\n#include "input_actual.inc"')
    fixture_text = replace_once(fixture_text, '#include "../host/hold_toggle.h"', '#include "hold_toggle.h"')
    fixture_text = fixture_text[:fixture_text.index('int main(int argc, char **argv) {')] + MAIN
    with tempfile.TemporaryDirectory(prefix='autoload-takeover-587-') as tmp:
        folder = Path(tmp)
        fixture = folder / 'takeover.c'; fixture.write_text(fixture_text)
        user = folder / 'user'; empty = folder / 'empty'; empty.mkdir()
        save = user / 'save' / ('0' * 32) / 'slot_00'; save.mkdir(parents=True)
        (save / 'progress.sav').write_bytes(b'synthetic, not game data')
        ns = {'__file__': str(ROOT / 'tests/test_input_background.py'), '__name__': 'autoload_fixture',
              'fixture': fixture, 'selected': (a.case,) if a.case else CASES, 'user': user, 'empty': empty}
        old = sys.argv
        sys.argv = [str(ROOT / 'tests/test_input_background.py'), '--cc', a.cc]
        try:
            exec(compile(text, '<reused input fixture>', 'exec'), ns)
            ns['main']()
        finally:
            sys.argv = old


def extract_block(text, marker):
    start = text.index(marker); end = text.index('{', start) + 1; depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}'); end += 1
    return text[start:end]


if __name__ == '__main__':
    main()
