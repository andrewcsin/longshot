"""Confined controller reads use broker input; ordinary SDL reads stay local.

Cuts the actual axis wrapper, using a native backend that sees no input and a
broker backend that does. Run: python -I tests/test_pad_broker_route.py --cc clang
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

ROOT = Path(__file__).resolve().parents[1]

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=os.environ.get('CC') or shutil.which('clang') or 'cc')
    args = parser.parse_args()
    source = block((ROOT / 'host/hos_sdl.c').read_text(encoding='utf-8'), 'int16_t hos_sdl_pad_axis(')
    fixture = r'''
#include <stdint.h>
#include <stdio.h>
static int confined, native_calls;
static int16_t native_axis(void *pad, int axis) { (void)pad; (void)axis; native_calls++; return 0; }
#define CALL(type, fn) native_axis
#define PAD_REMOTE(value) do { if (confined) return (value); } while (0)
static int16_t hos_pad_broker_axis(void *pad, int axis) { (void)pad; return axis == 0 ? 24000 : 0; }
SOURCE
int main(void) {
    if (hos_sdl_pad_axis((void *)1, 0) != 0 || native_calls != 1) return 1;
    confined = 1;
    if (hos_sdl_pad_axis((void *)1, 0) != 24000 || native_calls != 1) {
        fputs("FAIL: confined pad did not receive broker stick input\n", stderr); return 1;
    }
    puts("ok: confined broker input and ordinary native input");
    return 0;
}
'''.replace('SOURCE', source)
    with tempfile.TemporaryDirectory(prefix='pad-broker-route-') as tmp:
        c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check.exe'
        c.write_text(fixture, encoding='utf-8')
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', str(c), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

if __name__ == '__main__':
    main()
