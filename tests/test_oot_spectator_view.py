"""host/oot_spectator_view.h, the spectator's view matrix (down but not out's camera), without the game: for many eyes and targets the three rows are orthonormal,
the target lands straight ahead of the camera at its own distance (x = y = 0, z = minus the distance), the eye lands at the origin, a point that is not finite or two
points that are one make nothing and leave the output alone. --mutation NAME breaks the header one way and the fixture must fail; --mutations does every one.

    python -I -B tests/test_oot_spectator_view.py [--cc gcc] [--mutation NAME | --mutations]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "gcc", "--mutations"]

FIXTURE = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "oot_spectator_view.h"

static double view(const float m[12], const double p[3], int row) {
    return m[row * 4] * p[0] + m[row * 4 + 1] * p[1] + m[row * 4 + 2] * p[2] + m[row * 4 + 3];
}
int main(void) {
    const double eyes[][3] = {{0, 2, 4}, {-44.17, 118.4, 14.8}, {10, 0.5, -3}, {0, 50, 0.001}, {3, -2, 0}, {100, 100, 100}, {0.001, 1, 0}};
    const double targets[][3] = {{0, 1, 0}, {-43.1, 118.4, 17.1}, {10, 0, 3}, {0, 0, 0}, {3, 2, 5}, {-100, 40, 7}, {0, 0, 0}};
    for (unsigned i = 0; i < sizeof eyes / sizeof *eyes; i++) {
        float m[12];
        assert(oot_spectator_matrix(eyes[i], targets[i], m));
        double dist = 0;
        for (int k = 0; k < 3; k++) dist += (eyes[i][k] - targets[i][k]) * (eyes[i][k] - targets[i][k]);
        dist = sqrt(dist);
        for (int a = 0; a < 3; a++)
            for (int b = 0; b < 3; b++) {
                double dot = 0;
                for (int k = 0; k < 3; k++) dot += (double)m[a * 4 + k] * (double)m[b * 4 + k];
                assert(fabs(dot - (a == b ? 1.0 : 0.0)) < 1e-5);                      /* orthonormal rows */
            }
        assert(fabs(view(m, eyes[i], 0)) < 1e-3 && fabs(view(m, eyes[i], 1)) < 1e-3 && fabs(view(m, eyes[i], 2)) < 1e-3);       /* the eye is the origin */
        assert(fabs(view(m, targets[i], 0)) < 1e-3 && fabs(view(m, targets[i], 1)) < 1e-3);                                      /* the target is straight ahead */
        assert(fabs(view(m, targets[i], 2) + dist) < 1e-3 * (1 + dist));                                                          /* at its own distance, in front (minus z) */
    }
    /* the camera is upright: its right axis (row 0) has no height */
    {
        const double e[3] = {5, 9, -2}, t[3] = {1, 0, 1};
        float m[12];
        assert(oot_spectator_matrix(e, t, m) && m[1] == 0.0f);
    }
    /* what is not a view makes nothing */
    {
        const double e[3] = {1, 2, 3}, same[3] = {1, 2, 3}, bad[3] = {NAN, 0, 0}, inf[3] = {0, INFINITY, 0}, t[3] = {0, 0, 0};
        float m[12];
        memset(m, 0x5a, sizeof m);
        float keep[12];
        memcpy(keep, m, sizeof m);
        assert(!oot_spectator_matrix(e, same, m) && !memcmp(m, keep, sizeof m));
        assert(!oot_spectator_matrix(bad, t, m) && !memcmp(m, keep, sizeof m));
        assert(!oot_spectator_matrix(e, bad, m) && !memcmp(m, keep, sizeof m));
        assert(!oot_spectator_matrix(inf, t, m) && !memcmp(m, keep, sizeof m));
        assert(!oot_spectator_matrix(e, inf, m) && !memcmp(m, keep, sizeof m));
    }
    puts("PASS: the spectator's view matrix: orthonormal rows, the eye at the origin, the target straight ahead at its distance, nothing made from what is no view");
    return 0;
}
'''

# broken copies of the header (anchor text, replacement); each must make the fixture fail
MUTATIONS = {
    "yaw-args-swapped": ("atan2(x, z)", "atan2(z, x)"),
    "pitch-sign": ("pitch = atan2(y, sqrt(x * x + z * z))", "pitch = atan2(-y, sqrt(x * x + z * z))"),
    "pitch-ignores-depth": ("atan2(y, sqrt(x * x + z * z))", "atan2(y, fabs(x))"),
    "yaw-sign": ("yaw = atan2(x, z)", "yaw = atan2(-x, z)"),
    "axes-row0-sign": ("{{cy, 0, -sy}", "{{cy, 0, sy}"),
    "axes-row1-sign": ("{-sp * sy, cp, -sp * cy}", "{sp * sy, cp, -sp * cy}"),
    "axes-row2-sign": ("{cp * sy, sp, cp * cy}", "{-cp * sy, sp, cp * cy}"),
    "row0-tilted": ("{{cy, 0, -sy}", "{{cy, 0.1, -sy}"),
    "translation-sign": ("out[row * 4 + 3] = (float)-(", "out[row * 4 + 3] = (float)("),
    "translation-eye-x-lost": ("axes[row][0] * eye[0] + ", ""),
    "translation-eye-y-lost": (" + axes[row][1] * eye[1]", ""),
    "translation-eye-z-lost": (" + axes[row][2] * eye[2]", ""),
    "rows-not-stored": ("out[row * 4 + col] = (float)axes[row][col];", "out[row * 4 + col] = 0;"),
    "nan-eye-made": ("!isfinite(eye[i]) || ", ""),
    "nan-target-made": (" || !isfinite(target[i])", ""),
    "same-point-made": ("if (x * x + y * y + z * z < 1e-6) return 0;", ""),
    "near-point-refused": ("< 1e-6", "< 1e6"),
    "row-stride": ("out[row * 4 + col]", "out[row * 3 + col]"),
}


def build_and_run(cc, header_text):
    with tempfile.TemporaryDirectory(prefix="longshot-spectator-") as tmp:
        tmp = Path(tmp)
        (tmp / "oot_spectator_view.h").write_text(header_text, encoding="utf-8")
        (tmp / "check.c").write_text(FIXTURE, encoding="utf-8")
        exe = tmp / "check"
        flags = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
        r = subprocess.run([cc, *flags, "-I" + str(tmp), str(tmp / "check.c"), "-lm", "-o", str(exe)], capture_output=True, text=True)
        if r.returncode:
            return None, r.stdout + r.stderr
        return subprocess.run([str(exe)], capture_output=True, text=True), ""


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cc", default=os.environ.get("CC") or "gcc")
    ap.add_argument("--mutation", choices=sorted(MUTATIONS))
    ap.add_argument("--mutations", action="store_true")
    a = ap.parse_args()
    header = (ROOT / "host" / "oot_spectator_view.h").read_text(encoding="utf-8")
    if a.mutation or a.mutations:
        names = [a.mutation] if a.mutation else sorted(MUTATIONS)
        survived = []
        for name in names:
            old, new = MUTATIONS[name]
            assert header.count(old) >= 1, "mutation anchor missing: %s" % name
            r, why = build_and_run(a.cc, header.replace(old, new, 1))
            caught = r is None or r.returncode != 0
            print("%s: %s" % ("CAUGHT" if caught else "SURVIVED", name))
            if not caught:
                survived.append(name)
        if survived:
            print("FAIL: %d of %d broken copies survived: %s" % (len(survived), len(names), ", ".join(survived)))
            return 1
        print("PASS: all %d broken copies of the spectator's view matrix fail" % len(names))
        return 0
    r, why = build_and_run(a.cc, header)
    if r is None:
        print("FAIL: the fixture does not compile\n" + why)
        return 1
    sys.stdout.write(r.stdout)
    sys.stderr.write(r.stderr)
    return r.returncode


if __name__ == "__main__":
    sys.exit(main())
