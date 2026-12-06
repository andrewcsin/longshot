"""Rebinding the same program, buffers, or handles does not drop the draw's descriptors.

python -I -B tests/test_same_bind.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def before(text, start, end, early, late):
    part = text[text.index(start):text.index(end)]
    if part.index(early) > part.index(late):
        raise SystemExit(f"{start} bumps the bindings before checking they changed")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    source = (ROOT / "gpu" / "vk" / "vk_state_apply.cpp").read_text(encoding="utf-8")   # (the replay's state ops)
    handles = block(source, "bool handles_unchanged(")
    bufs = block(source, "bool buf_unchanged(")
    # (the handles' body, NOP_BIND_TEX/_SAMP/_IMG's and the engine's bind_handles; the ranges' body, NOP_BIND_UBO/_SSBO/_BUFS's
    # and the engine's bind_buffers: vk_state_apply.h's shared bodies)
    before(source, "void apply_bind_handles(", "void op_apply_stencil(", "handles_unchanged(", "s.bind_gen++")
    before(source, "void bind_ranges(", "} // namespace", "buf_unchanged(", "s.bind_gen++")
    for op in ("void op_apply_bind_bufs(", "void op_apply_bind_buf(", "void apply_bind_buffers("):
        if "bind_ranges(" not in block(source, op):
            raise SystemExit(f"{op} does not bind through the ranges' shared body")
    if "apply_bind_handles(" not in block(source, "void op_apply_bind_handles("):
        raise SystemExit("op_apply_bind_handles does not bind through the handles' shared body")
    before(source, "void op_apply_bind_program(", "void op_apply_bind_state(", "std::memcmp(&s.prog", "s.bind_gen++")
    fixture = f'''#include <cstdint>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do {{ if (!(x)) {{ std::fprintf(stderr, "FAIL:%d %s\\n", __LINE__, #x); std::exit(1); }} }} while (0)
{handles}
{bufs}
int main() {{
    const uint64_t have[] = {{1, 2, 3}};
    const uint64_t next[] = {{1, 2, 4}};
    CHECK(handles_unchanged(have, have, 3));
    CHECK(handles_unchanged(have, next, 0));
    CHECK(!handles_unchanged(have, next, 3));
    CHECK(!handles_unchanged(have, next, -1));
    CHECK(buf_unchanged(1, 2, 0x1000, 64, 1, 2, 0x1000, 64));
    CHECK(!buf_unchanged(1, 2, 0x1000, 64, 1, 2, 0x2000, 64));
    CHECK(!buf_unchanged(1, 2, 0x1000, 64, 1, 3, 0x1000, 64));
    std::printf("PASS: the same binding does not count as a new one\\n");
}}
'''
    with tempfile.TemporaryDirectory(prefix="same-bind-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
