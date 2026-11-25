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
    capability = block((ROOT / 'host/broker_windows.c').read_text(encoding='utf-8'), 'int hos_broker_has_pads(')
    remote_init = block((ROOT / 'host/pad_broker_windows.c').read_text(encoding='utf-8'), 'static BOOL CALLBACK remote_init(')
    fixture = r'''
#include <stdint.h>
#include <stdio.h>
#ifndef _WIN32
#define _WIN32
#endif
#include "pad_broker.h"
#include "broker_frame.h"
typedef int BOOL;
typedef void *PINIT_ONCE, *PVOID;
#define CALLBACK
#define TRUE 1
static int confined, adopted, remote, native_calls;
static uint32_t game_capabilities;
int hos_sandbox_confined(void) { return confined; }
CAPABILITY
REMOTE_INIT
int hos_pad_broker_remote(void) { return remote; }
static int16_t native_axis(void *pad, int axis) { (void)pad; (void)axis; native_calls++; return 0; }
#define CALL(type, fn) native_axis
int16_t hos_pad_broker_axis(void *pad, int axis) { (void)pad; return axis == 0 ? 24000 : 0; }
SOURCE
int main(void) {
    if (hos_sdl_pad_axis((void *)1, 0) != 0 || native_calls != 1) return 1;
    confined = 1; remote_init(NULL, NULL, NULL);
    if (hos_sdl_pad_axis((void *)1, 0) != 0 || native_calls != 2) return 2;
    adopted = 1; remote_init(NULL, NULL, NULL);
    if (hos_sdl_pad_axis((void *)1, 0) != 0 || native_calls != 3) return 3;
    game_capabilities = 1u << BROKER_PADS; remote_init(NULL, NULL, NULL);
    if (hos_sdl_pad_axis((void *)1, 0) != 24000 || native_calls != 3) {
        fputs("FAIL: confined pad did not receive broker stick input\n", stderr); return 1;
    }
    puts("ok: confined broker input and ordinary native input");
    return 0;
}
'''.replace('SOURCE', source).replace('CAPABILITY', capability).replace('REMOTE_INIT', remote_init)
    with tempfile.TemporaryDirectory(prefix='pad-broker-route-') as tmp:
        c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check.exe'
        c.write_text(fixture, encoding='utf-8')
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-I' + str(ROOT / 'host'), str(c), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

if __name__ == '__main__':
    main()
