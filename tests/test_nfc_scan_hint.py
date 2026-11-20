"""NFC scan hints finish enumeration during startup menu measurement.

Run: python3 -I tests/test_nfc_scan_hint.py
No game, window, controller or GPU needed.
"""
from pathlib import Path
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

root = Path(__file__).resolve().parents[1]
source = (root / 'gpu/vk/menu/nfc.cpp').read_text()
fixture = r'''
#include <cassert>
#include <cstdio>
struct Host { int (*nfc_scan)(int); const char* (*nfc_scan_name)(); };
Host* host = nullptr;
int state;
int scan(int) { return state; }
const char* name() { return "test"; }
''' + block(source, 'const char* nfc_scan_says(') + r'''
int main() {
    // The measurer asks variants 0, 1, ... until nullptr. It must stop even without a host.
    assert(nfc_scan_says(0));
    assert(!nfc_scan_says(1));
    Host h{}; host = &h;
    assert(nfc_scan_says(0)); assert(!nfc_scan_says(1));
    h.nfc_scan = scan; h.nfc_scan_name = name;
    for (state = 0; state <= 6; ++state) {
        assert(nfc_scan_says(0));
        assert(!nfc_scan_says(1));
        assert((nfc_scan_says(-1) != nullptr) == (state != 0));
    }
}
'''
with tempfile.TemporaryDirectory() as folder:
    cpp = Path(folder) / 'test.cpp'
    exe = Path(folder) / 'test'
    cpp.write_text(fixture)
    for compiler in ('g++', 'clang++'):
        subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror', str(cpp), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
print('PASS: NFC hint enumeration terminates for missing host and every scan state')
