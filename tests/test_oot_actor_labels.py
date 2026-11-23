"""The pure pieces of the bridge's `actors` and `labels` (host/oot_actor_labels.h), no game: the name-prefix
filter, the placement hash as JSON (hex and the decimal hash_id) and as a label's text, and the nearest-first order.
tests/oot_actor_labels_test.c is built with the header and run. Also checks that the bridge's two users of it still call it the
way the test does (host/hos_main.c oot_actors_run and oot_labels_tick, host/control_radar.inc cmd_labels).

python -I -B tests/test_oot_actor_labels.py [--cc gcc] [--source-root OTHER_CHECKOUT]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def need(cond, what):
    if not cond:
        print("FAIL: " + what, file=sys.stderr)
        sys.exit(1)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    a = p.parse_args()
    host = a.source_root / "host"
    main_c = (host / "hos_main.c").read_text(encoding="utf-8")
    radar = (host / "control_radar.inc").read_text(encoding="utf-8")
    need("oot_al_prefix_match(&prefixes, name)" in main_c and "oot_al_hash_json(ai.have_hash, ai.hash, hash, hash_id)" in main_c,
         "hos_main.c oot_actors_run filters by prefix and writes hash_id through host/oot_actor_labels.h")
    need("oot_al_sort(oot_actors_near, found)" in main_c, "hos_main.c oot_actors_run sorts nearest first before its limit")
    need("static void oot_labels_tick(" in main_c and "oot_labels_tick(c, actor, now);" in main_c, "hos_main.c calls oot_labels_tick on Link's update")
    need("oot_al_label_text2(r->name, r->have, r->hash, al.hash, al.fmt, al.names, l->text, sizeof l->text)" in radar, "control_radar.inc makes the label's text")
    need("oot_al_names_load(buf, t, err)" in radar and "oot_al_format_parse(fmt_text)" in radar, "control_radar.inc parses the names file and the format")
    need("l->color = oot_al_label_color(r->name, r->have, r->hash, al.colors, al.names)" in radar and "oot_al_colors_parse(colors_text)" in radar, "control_radar.inc colours the drawn labels and parses colors")
    need("hos_control_labels_named(" in main_c and "named_only" in radar, "named_only filters before the nearest-first cut in oot_labels_tick")
    need(radar.count("oot_al_anchor(") >= 2, "control_radar.inc places the drawn labels and the reply's u v with the same oot_al_anchor")
    need("oot_al_placed_actor(c, a)" in main_c, "hos_main.c oot_labels_tick keeps only placed actors by default")
    with tempfile.TemporaryDirectory(prefix="al-") as tmp:
        exe = os.path.join(tmp, "oot_actor_labels_test.exe" if os.name == "nt" else "oot_actor_labels_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(host),
                        str(ROOT / "tests" / "oot_actor_labels_test.c"), "-o", exe], check=True)
        r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        print(r.stderr, end="", file=sys.stderr)
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
