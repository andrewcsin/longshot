"""NVIDIA Reflex's sleep mode with frame generation (gpu/vk/vk_reflex.cpp wanted_mode, cut from the source and compiled
with stand-ins): while the renderer's frame generation runs (its own, AMD FSR 3.1's or NGX's DLSS-G) Reflex is at least On,
the row Off included, as NVIDIA Streamline keeps it for its DLSS-G; without frame generation the row decides; RX_VK_REFLEX
over both. Run with: python -I tests/test_reflex_fg_mode.py [--cxx clang++]"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[1])
p.add_argument('--cxx', default='clang++')
a = p.parse_args()
source = (a.source / 'gpu/vk/vk_reflex.cpp').read_text(encoding='utf-8')


def function(marker):
    start = source.index(marker)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


PROGRAM = r'''
#include <algorithm>
#include <cstdio>
#include <cstdlib>
struct { int reflex = 0; } opts;
static bool fg = false;
bool framegen_on() { return fg; }
''' + function('int wanted_mode()') + r'''
int main(int argc, char**) {
    const bool env_off = argc > 1;   // (run with RX_VK_REFLEX=0 in the environment)
    int bad = 0;
    for (int row = 0; row <= 2; row++)
        for (int f = 0; f <= 1; f++) {
            opts.reflex = row, fg = f;
            const int want = env_off ? 0 : f ? std::max(1, row) : row;
            if (wanted_mode() != want) {
                std::printf("FAIL: row %d, frame generation %s%s: mode %d, wanted %d\n", row, f ? "on" : "off",
                            env_off ? ", RX_VK_REFLEX=0" : "", wanted_mode(), want);
                bad = 1;
            }
        }
    if (!bad) std::printf("PASS: Reflex's mode with frame generation%s\n", env_off ? " (RX_VK_REFLEX=0 over it)" : "");
    return bad;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / 'reflex_fg.cpp'
    exe = Path(tmp) / ('reflex_fg' + ('.exe' if os.name == 'nt' else ''))
    src.write_text(PROGRAM, encoding='utf-8')
    subprocess.run([a.cxx, '-std=c++20', '-Wall', '-Wextra', '-Werror', '-D_CRT_SECURE_NO_WARNINGS', str(src), '-o', str(exe)],
                   check=True)
    env = {k: v for k, v in os.environ.items() if k != 'RX_VK_REFLEX'}
    r1 = subprocess.run([str(exe)], env=env)
    r2 = subprocess.run([str(exe), 'env-off'], env={**env, 'RX_VK_REFLEX': '0'})
    raise SystemExit(r1.returncode or r2.returncode)
