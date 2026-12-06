"""Controller health checks: low battery and SDL's controller update repeatedly slow (host/pad_health.h).

python -I -B tests/test_pad_health.py [--cc gcc]
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from compiler_command import compiler_command, parse_compiler  # noqa: E402

HARNESS = r"""
#include <stdio.h>
#include "pad_health.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(void) {
    /* Battery: the percent on its battery (hos_sdl_pad_battery), -1 on a cable or not known */
    CHECK(pad_health_battery_low(15) == 1);
    CHECK(pad_health_battery_low(0) == 1);
    CHECK(pad_health_battery_low(16) == 0);
    CHECK(pad_health_battery_low(100) == 0);
    CHECK(pad_health_battery_low(-1) == 0);   /* a cable, or not known */

    /* Poll stall tracker: normal <=10ms polls never trigger */
    PadPollStall s = {0};
    int64_t t = 1000000000LL;
    for (int i = 0; i < 20; i++, t += 4000000LL) {
        CHECK(pad_health_record_poll(&s, t, 4000000LL) == 0);
    }

    /* 5 stalls within 5s do not trigger; 6th triggers */
    for (int i = 0; i < 5; i++, t += 20000000LL) {
        CHECK(pad_health_record_poll(&s, t, 15000000LL) == 0);
    }
    CHECK(pad_health_record_poll(&s, t, 15000000LL) == 1);

    /* Recovery: quick polls keep it up until 15 s without a stall, then it clears */
    const int64_t last = t;
    t = last + PAD_HEALTH_STALL_CLEAR_NS;
    CHECK(pad_health_record_poll(&s, t, 4000000LL) == 1);
    t = last + PAD_HEALTH_STALL_CLEAR_NS + 1;
    CHECK(pad_health_record_poll(&s, t, 4000000LL) == 0);
    /* ...and the stalls before it no longer count: one more stall alone does not raise it */
    t += 1000000LL;
    CHECK(pad_health_record_poll(&s, t, 15000000LL) == 0);

    /* Recurrence: a new run of six raises it again */
    for (int i = 0; i < 4; i++) {
        t += 100000000LL;
        CHECK(pad_health_record_poll(&s, t, 15000000LL) == 0);
    }
    t += 100000000LL;
    CHECK(pad_health_record_poll(&s, t, 15000000LL) == 1);

    /* Sliding window across a boundary (BeanBot's case): a stall at 0.1 s, then six between 4.9 s and 5.1 s.
       A fixed window starting at 0.1 s would reset at 5.1 s; a sliding one sees six within 5 s */
    pad_health_stall_reset(&s);
    const int64_t b = 100000000000LL;
    CHECK(pad_health_record_poll(&s, b + 100000000LL, 15000000LL) == 0);
    const int64_t at[6] = {4900000000LL, 4940000000LL, 4980000000LL, 5020000000LL, 5060000000LL, 5100000000LL};
    for (int i = 0; i < 4; i++) CHECK(pad_health_record_poll(&s, b + at[i], 15000000LL) == 0);
    CHECK(pad_health_record_poll(&s, b + at[4], 15000000LL) == 1);   /* (0.1 s to 5.06 s: six within 5 s) */
    CHECK(pad_health_record_poll(&s, b + at[5], 15000000LL) == 1);

    /* Exactly six over just more than 5 s do not trigger; the next one inside 5 s of its five before does */
    pad_health_stall_reset(&s);
    for (int i = 0; i < 6; i++) CHECK(pad_health_record_poll(&s, b + i * 1000000001LL, 15000000LL) == 0);
    CHECK(pad_health_record_poll(&s, b + 5 * 1000000001LL + 900000000LL, 15000000LL) == 1);

    /* Reset clears stalled state; sparse stalls >5s apart do not trigger */
    pad_health_stall_reset(&s);
    CHECK(s.stalled == 0);
    for (int i = 0; i < 8; i++, t += 6000000000LL) {
        CHECK(pad_health_record_poll(&s, t, 15000000LL) == 0);
    }

    puts("PASS: controller battery and poll-stall health checks");
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default=None)
    args = parser.parse_args()
    cc = parse_compiler(args.cc) if args.cc else compiler_command("CC", "cc", "gcc", "clang")
    if not cc or cc[0] is None:
        raise SystemExit("no C compiler found")

    pad_sdl = (ROOT / "host/pad_sdl.c").read_text(encoding="utf-8")
    hos_sdl = (ROOT / "host/hos_sdl.c").read_text(encoding="utf-8")
    devices_rs = (ROOT / "game/crates/api/src/services/devices.rs").read_text(encoding="utf-8")
    controls_mod = (ROOT / "game/mods/controls/mod.toml").read_text(encoding="utf-8")

    assert "int hos_pad_health_status(void)" in pad_sdl, "pad_sdl.c must export hos_pad_health_status()"
    # (the battery through hos_sdl_pad_battery, which answers for the builder's pads too: no SDL call of its own)
    assert "hos_sdl_pad_battery(pads[i].gc)" in pad_sdl and "hos_sdl_pad_battery_low" not in pad_sdl, (
        "pad_sdl.c reads the battery through hos_sdl_pad_battery"
    )
    assert "SDL_GetGamepadPowerInfo" not in hos_sdl, "no SDL power call that bypasses the builder's pads"
    assert "host::pad_health_status()" in devices_rs and "s.pad_health" in devices_rs, (
        "api devices.rs must forward host::pad_health_status() into LsRendererStatus.pad_health"
    )
    assert "Bluetooth" not in controls_mod.split('id = "controller_health"')[1].split("[[settings]]")[0], (
        "the Controller health row does not name a transport it cannot measure (#3038 review, L4)"
    )
    assert 'id = "controller_health"' in controls_mod and "status.pad_health" in controls_mod, (
        "controls/mod.toml must show controller_health row"
    )

    with tempfile.TemporaryDirectory() as td:
        c_path = Path(td) / "test_pad_health.c"
        exe_path = Path(td) / ("test_pad_health.exe" if os.name == "nt" else "test_pad_health")
        c_path.write_text(HARNESS, encoding="utf-8")
        subprocess.run([*cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"),
                        str(c_path), "-o", str(exe_path)], check=True)
        run = subprocess.run([str(exe_path)], text=True, capture_output=True, check=True)
        print(run.stdout.strip())


if __name__ == "__main__":
    main()
