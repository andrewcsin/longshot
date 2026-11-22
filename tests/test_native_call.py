"""longshot/native's call from a script (host/modapi/native.c native_call; assets/modding/docs/native.md), game-free: the
function cut out of the real source and compiled with stand-ins for the native core (lsn_core_find, lsn_core_call) and
the adapter's error helpers.

- A mod calling its own native code ("add") needs nothing more: its own `native` was granted for it.
- A mod calling another mod's native code ("x/tool:poke") must list it as a dependency (as before) and hold the permission
  `native` itself: that code runs as the player, with everything the player can do, and the player accepted it for that
  mod's own script, not for any mod that names it. Without it the call is refused with PermissionError (permission
  "native") and never reaches the native code.
- The native function is told who called: the core gets the calling mod's id (its call_caller, LSN 1.2).

    python -I tests/test_native_call.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

HARNESS = r"""
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "modrt_internal.h"
#include "native_core.h"

static char message[400], fields[2][64];
static int calls, ncaller;
static char called[200], caller[200];

void modrt_message(lsapi_ctx *ctx, const char *fmt, ...) {
    (void)ctx;
    va_list a;
    va_start(a, fmt);
    vsnprintf(message, sizeof message, fmt, a);
    va_end(a);
}
void modrt_error_fields(lsapi_ctx *ctx, const char *first, const char *second) {
    (void)ctx;
    snprintf(fields[0], sizeof fields[0], "%s", first ? first : "");
    snprintf(fields[1], sizeof fields[1], "%s", second ? second : "");
}
static int fake_mod;
LsnMod *lsn_core_find(const char *id) { (void)id; return (LsnMod *)&fake_mod; }
int lsn_core_enabled(const LsnMod *m) { (void)m; return 1; }

/* (the core's call, whatever its arguments after the eighth: the calling mod's id, once it is passed) */
static LsnStatus stub_call(const char *mod, const char *fn, char **res, size_t *len, int n, const char *const *rest) {
    calls++;
    snprintf(called, sizeof called, "%s:%s", mod, fn);
    ncaller = n - 1;
    snprintf(caller, sizeof caller, "%s", n > 1 && rest[1] ? rest[1] : "-");
    *res = strdup("[1]");
    *len = 3;
    return LSN_OK;
}
#define lsn_core_call(t, f, a, al, r, rl, w, wc, ...) \
    stub_call(t, f, r, rl, (int)(sizeof((const char *[]){NULL, ##__VA_ARGS__}) / sizeof(const char *)), \
              (const char *[]){NULL, ##__VA_ARGS__})

#include "cut.c"

static int failed;
static void check(int ok, const char *what) {
    printf("%s - %s (message \"%s\", fields %s/%s, called %s by %s)\n", ok ? "ok" : "FAIL", what, message, fields[0],
           fields[1], called, caller);
    if (!ok) failed = 1;
}

int main(void) {
    ModDep dep;
    memset(&dep, 0, sizeof dep);
    dep.id = "x/tool";
    dep.kind = MOD_DEP_REQUIRED;
    ModManifest man;
    memset(&man, 0, sizeof man);
    man.deps = &dep, man.ndeps = 1;
    ModRt m;
    memset(&m, 0, sizeof m);
    m.id = "local/app", m.man = &man;
    lsapi_ctx ctx = {&m, LSAPI_CONTEXT_MOD, 0};
    lsapi_json out;

    const char *own = "add", *other = "x/tool:poke", *stranger = "y/other:poke";
    lsapi_status st = native_call(&ctx, (lsapi_str){other, strlen(other)}, (lsapi_json){"[]", 2}, &out);
    check(st == LSAPI_E_PERMISSION && calls == 0 && !strcmp(fields[0], "native"),
          "a dependency's native code, without the permission native: PermissionError, never called");
    m.granted = 1u << LSAPI_PERM_NATIVE;
    st = native_call(&ctx, (lsapi_str){other, strlen(other)}, (lsapi_json){"[]", 2}, &out);
    check(st == LSAPI_OK && calls == 1 && !strcmp(called, "x/tool:poke"), "with native: called");
    check(ncaller == 1 && !strcmp(caller, "local/app"), "and the native side is told who called");
    st = native_call(&ctx, (lsapi_str){stranger, strlen(stranger)}, (lsapi_json){"[]", 2}, &out);
    check(st == LSAPI_E_MOD_CALL && calls == 1, "a mod that is not a dependency: refused, native or not");
    m.granted = 0;
    calls = 0;
    st = native_call(&ctx, (lsapi_str){own, strlen(own)}, (lsapi_json){"[]", 2}, &out);
    check(st == LSAPI_OK && calls == 1 && !strcmp(called, "local/app:add") && !strcmp(caller, "local/app"),
          "its own native code: called (its native grant is what loaded it)");
    return failed;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or "gcc")
    a = p.parse_args()
    if not shutil.which(a.cc):
        print("not run: no C compiler %s" % a.cc)
        return 2
    src = (ROOT / "host/modapi/native.c").read_text(encoding="utf-8")
    cut = block(src, "static lsapi_status native_call(lsapi_ctx *ctx, lsapi_str name, lsapi_json args, lsapi_json *out) {")
    with tempfile.TemporaryDirectory(prefix="longshot-native-call-") as t:
        t = Path(t)
        (t / "cut.c").write_text(cut + "\n", encoding="utf-8")
        (t / "main.c").write_text(HARNESS, encoding="utf-8")
        exe = t / ("native_call" + (".exe" if os.name == "nt" else ""))
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wno-unused-function", "-I", str(t), "-I", str(ROOT / "host"),
                        "-I", str(ROOT / "host/modapi"), "-I", str(ROOT / "third_party/quickjs-ng"), "-I",
                        str(ROOT / "host/modapi/native"), str(t / "main.c"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print(r.stdout + r.stderr, end="")
    if r.returncode:
        print("FAIL: longshot/native's call")
        return 1
    print("PASS: longshot/native's call: a dependency's native code needs native, and is told who called")
    return 0


if __name__ == "__main__":
    sys.exit(main())
