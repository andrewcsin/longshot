"""Game-free: RX_VK_LOG_TEX_HASH's lines (gpu/vk/vk_texture.cpp pack_log_hash, spike S5's check) are hashes of the game's
data, so they go to a file of their own in the game folder's logs/ (longshot_texture_hashes.txt) and never to the log:
longshot_log.txt is what a crash report's log tail, the manual report and the Insert menu's Bug report carry off the PC.
The texture hash code is cut out of the source as it is (tests/srccut.py, from its comment to pack_first_upload) and
compiled with stand-ins for the renderer (a made-up texture of made-up bytes, the log recorded). Checks:

- a first whole upload hashed: no "texture hash" line reaches the log;
- the line is in logs/longshot_texture_hashes.txt, as nx2/texture_index.py --check-log reads it (its LOG_LINE), and the
  log says once where the hashes went.

python -I -B tests/test_tex_hash_file.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between  # noqa: E402
sys.path.insert(0, str(ROOT / "nx2"))
import texture_index  # noqa: E402

HEAD = r'''#include "texture_pack.h"
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
namespace mkwvk {
/* (the renderer's stand-ins: a texture of made-up bytes in guest memory, the log printed as "log: <line>", the logs folder
   the one the check gives) */
static std::string logs_dir;
static uint8_t guest[1 << 16];
struct Texture {
    uint32_t id = 7;
    uint64_t gpu = 0x1000;
    uint32_t nvn_format = 0x25;
    struct { uint32_t width = 64, height = 64, levels = 1; } d;
    bool astc = false;
    uint64_t blocks_hash = 0;
};
void logf(const char* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    std::printf("log: ");
    std::vprintf(fmt, a);
    std::printf("\n");
    va_end(a);
}
std::string log_path(const char* name) { return logs_dir + "/" + name; }
const uint8_t* guest_bytes(uint64_t gpu, uint64_t n, std::vector<uint8_t>& scratch) {
    (void)scratch;
    return gpu >= 0x1000 && gpu - 0x1000 + n <= sizeof guest ? guest + (gpu - 0x1000) : nullptr;
}
static texture_pack::Table pack_table;
static bool pack_on() { return false; }
namespace {
'''

MAIN = r'''
}  // namespace
}  // namespace mkwvk

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    mkwvk::logs_dir = argv[1];
    for (size_t i = 0; i < sizeof mkwvk::guest; i++) mkwvk::guest[i] = (uint8_t)(i * 131 + 7);
    mkwvk::Texture tex;
    mkwvk::pack_log_hash(tex, 16384);
    std::fflush(stdout);
    return 0;
}
'''


def check(cond, what):
    if not cond:
        raise SystemExit("test_tex_hash_file: FAIL: " + what)


def source():
    src = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    cut = between(src, "/// (RX_VK_LOG_TEX_HASH, spike S5)", "/// A texture's first whole upload")
    return HEAD + cut + MAIN


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="tex-hash-file-") as tmp:
        tmp = Path(tmp)
        (tmp / "hash.cpp").write_text(source(), encoding="utf-8")
        exe = tmp / ("hash.exe" if sys.platform == "win32" else "hash")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wno-unused-function", "-I", str(ROOT / "gpu/vk"),
                        str(tmp / "hash.cpp"), "-o", str(exe)], check=True)
        logs = tmp / "logs"
        logs.mkdir()
        out = subprocess.run([str(exe), str(logs)], capture_output=True, text=True, check=True).stdout
        log = [ln for ln in out.splitlines() if ln.startswith("log: ")]
        hashes = logs / "longshot_texture_hashes.txt"
        text = hashes.read_text(encoding="utf-8") if hashes.is_file() else ""
    check(not any("texture hash #" in ln for ln in log), "a texture's hash went to the log (crash reports and the Bug "
          "report carry it off the PC):\n" + "\n".join(log))
    print("ok: a texture's hash line never reaches the log")
    lines = [ln for ln in text.splitlines() if texture_index.LOG_LINE.search(ln)]
    check(len(lines) == 1 and " size 16384 " in lines[0], "logs/longshot_texture_hashes.txt does not hold the upload's "
          "line as texture_index.py --check-log reads it:\n%r" % text)
    check(sum("longshot_texture_hashes.txt" in ln for ln in log) == 1, "the log does not say once where the hashes "
          "went:\n" + "\n".join(log))
    print("ok: the line is in logs/longshot_texture_hashes.txt, as texture_index.py --check-log reads it; the log says where")
    print("PASS: RX_VK_LOG_TEX_HASH's lines stay out of the log")


if __name__ == "__main__":
    main()
