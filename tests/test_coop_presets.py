"""The Room rules page's presets (gpu/vk/coop_presets.h), without the game, a window or a network.

tests/coop_presets_test.cpp compiles the header as it is: the table's shape, what a preset gives a row, what a page adds up to (a preset, or Custom for any
other). It writes the table as text, and tests/coop_presets_engine_test.c reads that against the real engine (host/coop_state.c, compiled as it is): every rule
a preset names is labelled in the registry (it has a row) and in range, the presets are pairwise different pages and Co-op classic is the registry's
defaults, and the shared world, down but not out and the duel's terms read each preset as designed (the boss bit is in none, the PvP presets satisfy
coop_duel_terms with the sword-practice kit's three rules written by hand, the others refuse), the room's own refusals have nothing to say of any of them, and a room
signed with each preset's rules through the real charter is offered and accepted as such (a Co-op room opens the progress gate, a PvP setup room never does).

--mutation NAME breaks one place of the production header and the chain must fail; --mutations runs every one in turn, and each must fail.

    python -I -B tests/test_coop_presets.py [--cc gcc] [--cxx g++] [--mutation NAME | --mutations] [--source-root OLD_CHECKOUT]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc", "--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
HEADER = "gpu/vk/coop_presets.h"

# (file, the text once, what it becomes): each is a way the table or its logic could go wrong; the chain must notice every one
MUTATIONS = {
    # the table
    "boss-bit": (HEADER, "{{48, 3}, {51, 1}, {52, 1}}", "{{48, 35}, {51, 1}, {52, 1}}"),
    "world-unsupported-bit": (HEADER, "{{48, 3}, {51, 1}, {52, 1}}", "{{48, 7}, {51, 1}, {52, 1}}"),
    "world-without-enemies": (HEADER, "{{48, 3}, {51, 1}, {52, 1}}", "{{48, 1}, {51, 1}, {52, 1}}"),
    "difficulty-dropped": (HEADER, "{{48, 3}, {51, 1}, {52, 1}}", "{{48, 3}, {52, 1}}"),
    "damage-dropped": (HEADER, "{{48, 3}, {51, 1}, {52, 1}}", "{{48, 3}, {51, 1}}"),
    "downed-mode-off": (HEADER, "{{56, 1}, {58, 45}", "{{56, 0}, {58, 45}"),
    "spectate-off": (HEADER, "{61, 1}, {62, 12}", "{61, 0}, {62, 12}"),
    "bleed-changed": (HEADER, "{58, 45}", "{58, 46}"),
    "hold-out-of-range": (HEADER, "{59, 30}", "{59, 3}"),
    "hearts-changed": (HEADER, "{62, 12}", "{62, 13}"),
    "place-dropped": (HEADER, "{99, 67}", "{99, 3}"),
    "bodies-dropped": (HEADER, "{99, 67}", "{99, 64}"),
    "presence-unsupported-bit": (HEADER, "{99, 67}", "{99, 227}"),
    "pvp-mode-missing": (HEADER, "{{80, 1}, {16, 1}, {18, 200}", "{{80, 0}, {16, 1}, {18, 200}"),
    "pvp-combat-missing": (HEADER, "{{80, 1}, {16, 1}, {18, 100}", "{{80, 1}, {16, 0}, {18, 100}"),
    "quick-hearts": (HEADER, "{31, 5}", "{31, 10}"),
    "quick-damage": (HEADER, "{18, 200}", "{18, 100}"),
    "native-hearts": (HEADER, "{31, 10}", "{31, 20}"),
    "native-damage": (HEADER, "{18, 100}", "{18, 150}"),
    "quick-shield": (HEADER, "{20, 700}, {21, 0}, {31, 5}", "{20, 700}, {21, 1}, {31, 5}"),
    "quick-arena-off": (HEADER, "{31, 5}, {34, 3}, {35, 0}, {36, 0}, {37, 1}", "{31, 5}, {34, 3}, {35, 0}, {36, 0}, {37, 0}"),
    "native-rounds": (HEADER, "{31, 10}, {34, 3}", "{31, 10}, {34, 5}"),
    "native-grace": (HEADER, "{18, 100}, {19, 1}, {20, 700}", "{18, 100}, {19, 1}, {20, 500}"),
    "native-healing": (HEADER, "{34, 3}, {35, 0}, {36, 0}, {37, 1}, {38, 0}, {39, 0}, {97, 1}};\n\n/// The rules", "{34, 3}, {35, 1}, {36, 0}, {37, 1}, {38, 0}, {39, 0}, {97, 1}};\n\n/// The rules"),
    "categories-keys-per-player": (HEADER, "{1, 1, 1, 1, 2, 0, 0}", "{1, 1, 1, 1, 0, 0, 0}"),
    "categories-rupees-pool": (HEADER, "{1, 1, 1, 1, 2, 0, 0}", "{1, 1, 1, 1, 2, 2, 0}"),
    # the logic
    "value-ignores-table": (HEADER, "if (t.rule[i].id == id) return t.rule[i].value;", "if (t.rule[i].id == id) return def;"),
    "value-for-custom": (HEADER, "    default: return {nullptr, 0};", "    default: return {kPvpNativeRules, 1};"),
    "matches-skips-categories": (HEADER, "if (category[i] != kCategoryDefault[i]) return false;", "if (false) return false;"),
    "matches-skips-rows": (HEADER, "if (row[i].value != value(preset, row[i].id, row[i].def)) return false;", "if (false) return false;"),
    "matches-needs-no-row": (HEADER, "if (!found) return false;", "if (!found) continue;"),
    "matches-custom": (HEADER, "if (preset < 0 || preset >= kCount) return false;", "if (preset < 0) return false;"),
    "detect-says-classic": (HEADER, "    return kCustom;\n}\n\n}  // namespace", "    return kClassic;\n}\n\n}  // namespace"),
    "detect-skips-last": (HEADER, "for (int p = 0; p < kCount; p++)\n        if (matches(p, category, row, n)) return p;", "for (int p = 0; p < kCount - 1; p++)\n        if (matches(p, category, row, n)) return p;"),
}


def source(root, mutation):
    text = (root / HEADER).read_text(encoding="utf-8")
    if mutation:
        _, old, new = MUTATIONS[mutation]
        if text.count(old) != 1:
            raise SystemExit("mutation anchor missing or ambiguous: " + mutation)
        text = text.replace(old, new, 1)
    return text


def run(cc, cxx, root, temp, mutation=None):
    """The whole chain once; (ok, output)"""
    folder = temp / (mutation or "plain")
    folder.mkdir()
    header = folder / "coop_presets.h"
    header.write_text(source(root, mutation), encoding="utf-8")
    logic = folder / ("logic.exe" if os.name == "nt" else "logic")
    command = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", '-DCOOP_PRESETS_HEADER="%s"' % header.as_posix(),
               str(root / "tests/coop_presets_test.cpp"), "-o", str(logic)]
    r = subprocess.run(command, capture_output=True, text=True)
    if r.returncode:   # (a mutation that does not compile is no proof that anything notices it)
        sys.stdout.write(r.stdout + r.stderr)
        raise SystemExit("FAIL: the fixture does not compile" + (" (mutation %s)" % mutation if mutation else ""))
    r = subprocess.run([str(logic), "--dump", str(folder / "dump.txt")], capture_output=True, text=True)
    if r.returncode:
        return False, r.stdout + r.stderr
    dump = folder / "dump.txt"
    out = r.stdout
    engine = temp / ("engine.exe" if os.name == "nt" else "engine")
    r = subprocess.run([str(engine), str(dump)], capture_output=True, text=True)
    return r.returncode == 0, out + r.stdout + r.stderr


def build_engine(cc, root, temp):
    host = root / "host"
    mono = root / "third_party/monocypher"
    subprocess.run([cc, "-std=c99", "-O1", "-c", str(mono / "monocypher.c"), "-o", str(temp / "mono.o")], check=True)
    command = [cc, "-std=gnu11", "-D_POSIX_C_SOURCE=200809L", "-D_CRT_SECURE_NO_WARNINGS", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
               "-I" + str(host), "-I" + str(mono)]
    if os.name != "nt":
        command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie"]
    command += [str(root / "tests/coop_presets_engine_test.c"), str(host / "coop_proto.c"), str(host / "coop_arena.c"), str(host / "coop_duel.c"),
                str(host / "coop_downed_room.c"), str(host / "coop_downed.c"), str(host / "coop_world.c"), str(host / "coop_owner.c"),
                str(host / "coop_ledger.c"), str(temp / "mono.o"), "-o", str(temp / ("engine.exe" if os.name == "nt" else "engine"))]
    if os.name != "nt":
        command += ["-lm", "-pthread"]
    r = subprocess.run(command, capture_output=True, text=True)
    if r.returncode:
        sys.stdout.write(r.stdout + r.stderr)
        raise SystemExit("FAIL: the engine fixture does not compile")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    p.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="break one place of the production header: the chain must fail")
    p.add_argument("--mutations", action="store_true", help="every mutation in turn; every one must fail")
    a = p.parse_args()
    root = a.source_root.resolve()
    if not (root / HEADER).exists():
        print("FAIL: %s does not exist" % HEADER)
        return 1
    with tempfile.TemporaryDirectory(prefix="longshot-coop-presets-") as name:
        temp = Path(name)
        build_engine(a.cc, root, temp)
        if a.mutations:
            alive = []
            for mutation in sorted(MUTATIONS):
                ok, out = run(a.cc, a.cxx, root, temp, mutation)
                print("mutation %-28s %s" % (mutation, "SURVIVED" if ok else "killed"))
                if ok:
                    alive.append(mutation)
            if alive:
                print("FAIL: the chain passed with these places broken: " + ", ".join(alive))
                return 1
            print("PASS: the chain fails with each of %d places broken" % len(MUTATIONS))
            return 0
        ok, out = run(a.cc, a.cxx, root, temp, a.mutation)
        sys.stdout.write(out)
        if a.mutation:
            print(("FAIL: the chain passed with %s broken" if ok else "PASS: the chain fails with %s broken (expected)") % a.mutation)
            return 1 if ok else 0
        if not ok:
            print("FAIL: the presets' table does not hold")
            return 1
        return 0


if __name__ == "__main__":
    sys.exit(main())
