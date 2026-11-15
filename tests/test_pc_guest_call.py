"""The wheel's real guest-call wrapper restores every caller register on return."""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="clang")
    args = parser.parse_args()
    source = (ROOT / "host/pc_controls.c").read_text(encoding="utf-8")
    start = source.index("uint64_t hos_pc_game_call(")
    end = source.index("int hos_pc_mouse(", start)
    wrapper = source[start:end]
    fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef struct { uint64_t x[32], sp, pc, vreg[32][2]; uint32_t flags; } Ctx;
typedef void (*A64Fn)(Ctx *);
static void guest(Ctx *c) {
    assert(c->x[0] == 11 && c->x[4] == 55 && c->x[30] == 0 && c->vreg[1][0] == 0);
    c->x[0] = 77; c->x[20] = 123; c->sp = 1; c->pc = 2; c->vreg[31][1] = 3; c->flags = 4;
}
static A64Fn a64_lookup(uint64_t entry) { return entry == 0x1234 ? guest : 0; }
WRAPPER
int main(void) {
    Ctx context, before;
    memset(&context, 0xa5, sizeof context); before = context;
    const uint64_t args[5] = {11,22,33,44,55};
    assert(hos_pc_game_call(&context, 0x1234, args) == 77);
    assert(!memcmp(&context, &before, sizeof context));
    assert(hos_pc_game_call(0, 0x1234, args) == 0);
    assert(hos_pc_game_call(&context, 0, args) == 0);
    assert(hos_pc_game_call(&context, 0x1234, 0) == 0);
    assert(!memcmp(&context, &before, sizeof context));
}
'''.replace("WRAPPER", wrapper)
    with tempfile.TemporaryDirectory(prefix="wheel-context-") as tmp:
        source = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture.exe"
        source.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cc, "-x", "c", "-std=c11", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: wheel guest-call arguments/result, full register restoration and null/unknown entries")

if __name__ == "__main__":
    main()
