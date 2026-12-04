"""The game's side of the builder's sound (host/audio_broker.c) against a stand-in builder (tests/audio_broker_test.c):
the output, the lists, a DualSense's sound card by its container and its speaker's side stream, the microphone, a
builder gone quiet. The builder's side is build_core::audio_block's tests. Linux; no device, no game.

python -I -B tests/test_audio_broker.py [--cc cc]
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
# (host/hos.h's few calls audio_broker.c makes: the fixture defines them)
HOS_H = '''#pragma once
#include <stdint.h>
int64_t hos_now_ns(void);
void hos_sleep_ns(int64_t ns);
void hos_log(const char *fmt, ...);
'''


def main():
    if not sys.platform.startswith('linux'):
        print('SKIP: Linux only')
        return 0
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--cc', default='cc')
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix='audio-broker-') as t:
        folder = Path(t)
        (folder / 'hos.h').write_text(HOS_H, encoding='utf-8')
        shutil.copy(ROOT / 'host/audio_broker.c', folder / 'audio_broker.c')
        exe = folder / 'fixture'
        subprocess.run([a.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-I', str(folder), '-I', str(ROOT / 'host'),
                        '-I', str(ROOT / 'host/posix'), str(folder / 'audio_broker.c'), str(ROOT / 'tests/audio_broker_test.c'),
                        '-lpthread', '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=60)
    return 0


if __name__ == '__main__':
    sys.exit(main())
