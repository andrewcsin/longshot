#!/usr/bin/env python3
"""(issue 1563) The renderer copies the host's callback table; the copy must stop where the host's
table actually ends. A v35 renderer onto an older host must not read bytes the host never wrote:
those bytes look like a callback pointer, and the menu's Keyboard row would call them. This compiles
the real copy ladder from gpu/vk/vk_main.cpp against the real MkwVkHost from gpu/vk/vk_api.h and
proves a version-34 host leaves keyboard_counts null while a version-35 host keeps it.

The header needs the Vulkan headers for a few NVN mirror types: point LONGSHOT_VULKAN_HEADERS at
them, or the run_all harness skips this when they are missing (same rule as the other vk fixtures)."""
import argparse
import os
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VK = os.path.join(ROOT, 'gpu', 'vk')


def read(p):
    with open(p, encoding='utf-8') as f:
        return f.read()


def vk_headers(given=None):
    if given and os.path.exists(os.path.join(given, 'vulkan', 'vulkan.h')):
        return given
    env = os.environ.get('LONGSHOT_VULKAN_HEADERS')
    if env and os.path.exists(os.path.join(env, 'vulkan', 'vulkan.h')):
        return env
    for cand in ('/usr/include', '/usr/local/include'):
        if os.path.exists(os.path.join(cand, 'vulkan', 'vulkan.h')):
            return cand
    return None


def copy_block(main):
    start = main.find('const size_t copy_size =')
    assert start >= 0, 'vk_main.cpp: the host table copy is not bounded by the host\'s version'
    end = main.index(';', main.index('sizeof(MkwVkHost)', start)) + 1
    block = main[start:end]
    assert 'offsetof(MkwVkHost' in block, 'the copy size is not a ladder over the host table'
    return block


def check(given_headers=None, given_cxx=None):
    main = read(os.path.join(VK, 'vk_main.cpp'))
    api = read(os.path.join(VK, 'vk_api.h'))

    block = copy_block(main)
    assert 'offsetof(MkwVkHost, ab_frame)' in block, \
        'the ladder does not bound a host before ab_frame'
    assert 'offsetof(MkwVkHost, keyboard_counts)' in block and 'sizeof(MkwVkHost)' in block, \
        'the ladder does not stop before keyboard_counts, the last version 46 field'

    hdr = vk_headers(given_headers)
    assert hdr, 'not found here: vulkan_headers'

    src = f'''
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include "vk_api.h"

static int real_policy_one(int) {{ return 1; }}
static int real_policy_ab(int64_t, int64_t) {{ return 1; }}

static int probe(unsigned v) {{
    /* a host whose table ends at its version's last field, with the bytes past it poisoned */
    unsigned char *raw = new unsigned char[sizeof(MkwVkHost)];
    memset(raw, 0, sizeof(MkwVkHost));
    MkwVkHost *h = (MkwVkHost *)raw;
    size_t upto = (v >= 46) ? sizeof(MkwVkHost)
                : (v >= 36) ? offsetof(MkwVkHost, keyboard_counts)
                : (v >= 35) ? (offsetof(MkwVkHost, cheat_set) + sizeof(h->cheat_set))
                : (v == 34) ? (offsetof(MkwVkHost, ab_frame) + sizeof(h->ab_frame))
                            : (offsetof(MkwVkHost, rumble_test) + sizeof(h->rumble_test));
    h->version = v;
    memset(raw + upto, 0xA5, sizeof(MkwVkHost) - upto);   /* what a shorter host never wrote */
    if (v >= 34) h->ab_frame = real_policy_ab;
    if (v >= 46) h->keyboard_counts = real_policy_one;

    MkwVkHost copy;
    memset(&copy, 0, sizeof copy);
    {block}
    const size_t bytes = std::min(sizeof(MkwVkHost), copy_size);
    memcpy(&copy, h, bytes);
    if (v < 46 && copy.keyboard_counts) {{
        std::printf("VERSION %u: keyboard_counts is NOT null after the copy\\n", v);
        return 1;
    }}
    if (v >= 34 && copy.ab_frame != real_policy_ab) {{
        std::printf("VERSION %u: the copy lost a callback the host has\\n", v);
        return 1;
    }}
    if (v >= 46 && copy.keyboard_counts != real_policy_one) {{
        std::printf("VERSION %u: its own callback did not survive the copy\\n", v);
        return 1;
    }}
    delete[] raw;
    return 0;
}}

int main() {{
    for (unsigned v = 14; v <= 46; v++)
        if (probe(v)) return 1;
    std::printf("ok\\n");
    return 0;
}}
'''
    with tempfile.TemporaryDirectory(prefix='longshot-host-compat-') as td:
        c = os.path.join(td, 't.cpp')
        with open(c, 'w', encoding='utf-8') as f:
            f.write(src)
        cxx = given_cxx or os.environ.get('CXX', 'g++')
        args = [cxx, '-std=c++17', '-I', VK, '-I', hdr, '-o', os.path.join(td, 't')]
        if 'clang' not in cxx:   # (g++'s C++ front end has no _Static_assert; rx_nvn.h is shared C/C++)
            args += ['-D_Static_assert(...)=static_assert(__VA_ARGS__)']
        r = subprocess.run(args + [c], capture_output=True, text=True)
        assert r.returncode == 0, f'fixture did not compile:\n{r.stderr}'
        run = subprocess.run([os.path.join(td, 't')], capture_output=True, text=True)
        assert run.returncode == 0 and 'ok' in run.stdout, \
            f"the copy reads past the host's table: {run.stdout}{run.stderr}"


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--headers', default=None, help='the Vulkan headers folder (run_all passes {vulkan_headers})')
    ap.add_argument('--cxx', default=None, help='the C++ compiler (run_all passes {cxx})')
    a = ap.parse_args()
    check(a.headers, a.cxx)
    print('PASS: the host table copy stops where the host ends; older hosts never gain a made-up callback')
