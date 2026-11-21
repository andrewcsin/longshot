"""The physics glue and cloth powf calls remain lifted, with no speculative calls.

python -I -B tests/test_oot_glue.py [--cxx c++]
"""
import argparse
import contextlib
import io
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402
import split_hot  # noqa: E402

SOURCE = '''#include "a64.h"
void f_85751000(Ctx *A64_NOESC);
void f_801c0d7c(Ctx *__restrict A64_NOESC c) {
    c->memory[0]++;
}
void f_804f8990(Ctx *__restrict A64_NOESC c) {
    c->memory[0] += 2;
}
void f_80825860(Ctx *__restrict A64_NOESC c) {
    c->memory[0] += 3;
}
void f_80171890(Ctx *__restrict A64_NOESC c) {
    c->memory[0] += 4;
}
void f_8003d320(Ctx *__restrict A64_NOESC c) {
    c->x[30] = 0x8003d8d0ULL; f_85751000(c);
    c->x[30] = 0x8003d8e4ULL; f_85751000(c);
}
void f_80000000(Ctx *__restrict A64_NOESC c) {
    c->memory[1]++;
    c->memory[1]++;
    c->memory[1]++;
    c->memory[1]++;
    c->memory[1]++;
    c->memory[1]++;
    c->memory[1]++;
}
'''


def pieces(path, source):
    path.mkdir()
    (path / "code_hot.c").write_text(source, encoding="utf-8")
    with contextlib.redirect_stdout(io.StringIO()):
        split_hot.split(str(path), 2)
    return {p.read_text(encoding="utf-8") for p in path.glob("code_hot_[0-9]*.c")}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        for supported in (False, True):
            patched, _, _ = oot_patches.patch_file(SOURCE, "code_hot.c", supported)
            assert patched == SOURCE
            before = pieces(path / ("before%d" % supported), SOURCE)
            after = pieces(path / ("after%d" % supported), patched)
            unrelated = next(p for p in before if "void f_80000000(" in p)
            assert "void f_801c0d7c(" not in unrelated
            assert unrelated in after
        (path / "a64.h").write_text('''#include <stdint.h>
#define A64_NOESC
typedef struct { uint64_t x[31]; unsigned char memory[4]; } Ctx;
''', encoding="utf-8")
        # Each call writes guest memory, including an errno-like byte and a stack-like byte.
        # The first key is repeated on the next invocation; a replay would miss the writes.
        harness = '''#include <assert.h>
static int calls;
void f_85751000(Ctx *c) {
    ++calls;
    assert(c->x[30] == (calls % 2 ? 0x8003d8d0ULL : 0x8003d8e4ULL));
    c->memory[2]++;
    if (!c->x[5]) c->memory[3]++;
}
int main(void) {
    Ctx c = {0};
    f_8003d320(&c);
    assert(calls == 2 && c.memory[2] == 2 && c.memory[3] == 2);
    f_8003d320(&c);
    assert(calls == 4 && c.memory[2] == 4 && c.memory[3] == 4);
    return 0;
}
'''
        src = path / "fixture.cpp"
        src.write_text(patched + harness, encoding="utf-8")
        exe = path / "fixture"
        subprocess.run([args.cxx, str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
