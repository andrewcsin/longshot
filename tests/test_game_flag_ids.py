"""A mod's content flags by their ids in longshot/game, without a game (host/modapi/game_events.c modrt_flag_name over
host/mod_content.c mod_content_flag_ref; assets/modding/docs/content.md#flags).

The runtime takes a mod's content by its id (items.grant(":Rupee7")); game.flags and flagChanged take its flags so too:
":Seen" is the calling mod's own flag, "owner/name:Seen" another mod's, each read as its game name, the mod's word (M and
the FNV-1a 32 of its id, 8 hex digits) and the id, as content.flag names it.

- modrt_flag_name and the naming it calls are cut from the real sources (tests/srccut.py) and compiled with stand-ins for
  the runtime's string and mod: a game name passes as it is (the same text, no copy), ":Seen" and "owner/name:Seen" are
  the names content.flag makes (checked against this file's own FNV-1a), and a name with a ":" that names no flag (no id,
  an id that is not a declaration's, a second ":", no mod for ":id", a buffer too short) is refused;
- the sources: game.flags.get, has and set ask modrt_flag_name before they read or check the flag, and flagChanged's on()
  keeps a ":id" filter as its game name (a new block in place of the given one, which bindings.c hands over by address),
  so the event's flag matches it.

    python -I tests/test_game_flag_ids.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block   # noqa: E402

HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
enum { MOD_CONTENT_ID = @ID@, MOD_CONTENT_NAME = @NAME@ };
typedef struct { const char *ptr; size_t len; } lsapi_str;
typedef struct { char *id; } ModRt;
@CUT@

static const char *named(const char *mod, const char *name, size_t cap) {
    static char buf[256];
    static char out[256];
    ModRt m = {(char *)mod};
    lsapi_str r;
    if (!modrt_flag_name(mod ? &m : NULL, (lsapi_str){name, strlen(name)}, buf, cap, &r)) return "(none)";
    if (r.ptr != name && r.ptr != buf) return "(elsewhere)";
    snprintf(out, sizeof out, "%s%.*s", r.ptr == name ? "=" : "", (int)r.len, r.ptr);
    return out;
}

int main(void) {
    printf("%s\n", named("features/flags", "PlayerStatus.Life", 64));
    printf("%s\n", named("features/flags", ":Seen", 64));
    printf("%s\n", named("features/flags", "other/mod:Seen", 64));
    printf("%s\n", named("features/flags", ":9Seen", 64));
    printf("%s\n", named("features/flags", ":", 64));
    printf("%s\n", named("features/flags", "a:b:c", 64));
    printf("%s\n", named(NULL, ":Seen", 64));
    printf("%s\n", named("features/flags", ":Seen", 8));
    printf("%s\n", named("features/flags", ":A234567890123456789012345", 64));
    return 0;
}
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def fnv32(s):
    h = 0x811c9dc5
    for ch in s.encode("utf-8"):
        h = ((h ^ ch) * 0x01000193) & 0xffffffff
    return h


def check_sources():
    services = (ROOT / "host/modapi/services_game.c").read_text(encoding="utf-8")
    writes = (ROOT / "host/modapi/writes.c").read_text(encoding="utf-8")
    events = (ROOT / "host/modapi/game_events.c").read_text(encoding="utf-8")
    bindings = (ROOT / "host/modapi/bindings.c").read_text(encoding="utf-8")
    for name, src, start, read in (
            ("get", services, "lsapi_status lsapi_impl_game_flags_get(", "flag_value(name"),
            ("has", services, "lsapi_status lsapi_impl_game_flags_has(", "flag_value(name"),
            ("set", writes, "lsapi_status lsapi_impl_game_flags_set(", "check(ctx, \"game.flags.set\", name")):
        body = block(src, start)
        check(0 <= body.find("modrt_flag_name(ctx->mod, name") < body.find(read),
              "game.flags.%s does not name the flag (modrt_flag_name) before it reads it" % name)
    refused = block(events, "int modrt_watch_refused(ModRt *m, int event, void **match) {")
    check(0 <= refused.find("modrt_flag_name(m, f->flag") < refused.find("*match = g")
          < refused.find("modrt_game_flag_hash(f->flag.ptr"),
          "flagChanged.on() does not keep a \":id\" filter as its game name before it checks the flag")
    check("modrt_watch_refused(m, magic, &match)" in bindings,
          "bindings.c does not hand flagChanged's filter over by address (the kept one may be another block)")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    content = (ROOT / "host/mod_content.c").read_text(encoding="utf-8")
    header = (ROOT / "host/mod_content.h").read_text(encoding="utf-8")
    events = (ROOT / "host/modapi/game_events.c").read_text(encoding="utf-8")
    cut = "\n".join([block(content, s) for s in (
        "static uint32_t fnv32(const char *s) {",
        "void mod_content_word(const char *mod_id, char *out) {",
        "int mod_content_id_ok(const char *id) {",
        "int mod_content_flag_ref(const char *caller, const char *ref, size_t len, char *out, size_t cap) {")]
        + [block(events, "int modrt_flag_name(const ModRt *m, lsapi_str name, char *buf, size_t cap, lsapi_str *out) {")])
    src = (HARNESS.replace("@ID@", re.search(r"MOD_CONTENT_ID = (\d+)", header).group(1))
           .replace("@NAME@", re.search(r"MOD_CONTENT_NAME = (\d+)", header).group(1)).replace("@CUT@", cut))
    with tempfile.TemporaryDirectory(prefix="flag-ids-") as tmp:
        tmp = Path(tmp)
        c = tmp / "t.c"
        c.write_text(src, encoding="utf-8")
        exe = tmp / ("t.exe" if os.name == "nt" else "t")
        subprocess.run([a.cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "the harness: %s%s" % (r.stdout, r.stderr))
        got = r.stdout.splitlines()
    want = ["=PlayerStatus.Life", "M%08x.Seen" % fnv32("features/flags"), "M%08x.Seen" % fnv32("other/mod"),
            "(none)", "(none)", "(none)", "(none)", "(none)", "(none)"]
    what = ["a game name as it is", "\":Seen\" the mod's own, as content.flag names it", "\"other/mod:Seen\" that mod's",
            "an id that is not a declaration's", "no id", "a second \":\"", "\":id\" with no mod", "a buffer too short",
            "an id over the longest"]
    for g, w, x in zip(got, want, what):
        check(g == w, "%s: %r, not %r" % (x, g, w))
    check(len(got) == len(want), "the harness printed %d lines" % len(got))
    check_sources()
    print("PASS: a mod's content flags by their ids in game.flags and flagChanged (\":Seen\", \"owner/name:Seen\")")


if __name__ == "__main__":
    main()
