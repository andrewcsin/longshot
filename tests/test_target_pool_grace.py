"""RX_VK_IMAGE_REUSE and RX_VK_TARGET_POOL_GRACE (gpu/vk/vk_texture.cpp pool_trim): an image put in the render target pool
in the last few presents is not counted out by the pool's bound while the pool holds no more than twice it, so the dead
targets a present lets go of are taken by the next presents' targets instead of being destroyed and made new. No game or
GPU required.

Runs the real pool (struct Pooled, pool_put, pool_destroy, pool_trim, image_reuse_on, pool_grace), cut from vk_texture.cpp
with target_pool.h, against stand-ins for the driver, each case in a process of its own with RX_VK_TARGET_POOL_GRACE,
RX_VK_POOL_IDLE and RX_VK_IMAGE_REUSE taken out of its environment and set as the case says:

  - over the bound, images within their grace stay; past it, the oldest go until the pool is under the bound;
  - the idle limit (RX_VK_POOL_IDLE) still takes an image whatever its grace;
  - while VRAM is short (pool_pressure) there is no grace;
  - RX_VK_TARGET_POOL_GRACE=0 (an image put in at this very present counted out too) and RX_VK_IMAGE_REUSE=0: the bound
    counts every image, as before;
  - a grace at or over the idle limit (RX_VK_TARGET_POOL_GRACE=8, or RX_VK_POOL_IDLE=2) is kept under it: the bound acts
    on an image as old as the idle limit;
  - over twice the bound the images in their grace go too, oldest first, and the most held over the bound is counted.

python -I -B tests/test_target_pool_grace.py [--cxx g++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402
import srccut   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <list>
#include <mutex>
#include <unordered_map>
#include <vector>
#include "target_pool.h"
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
namespace mkwvk {
struct Obj { int id; };
using VkImage = Obj*;
using VkImageView = Obj*;
using VkDeviceMemory = Obj*;
using VkBuffer = Obj*;
using VmaAllocation = Obj*;
#define VK_NULL_HANDLE nullptr
constexpr int VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU = 1;
struct { int device = 0; struct { int deviceType = 0; } props; } dev;   // (a discrete GPU: pool_trim's idle limit kIdlePresents)
int views_destroyed = 0, images_destroyed = 0;
void destroy_image_later(VkImage, VmaAllocation, std::vector<VkImageView> views) {   // (vk_vma.cpp's reaper)
    images_destroyed++, views_destroyed += (int)views.size();
}
int reuse_memory_level() { return 0; }
uint64_t target_block_bytes() { return 16ull << 20; }
bool allocation_fit_info(VmaAllocation, uint64_t* bytes, uint64_t* offset, uint32_t* type, bool* dedicated) {
    *bytes = 0, *offset = 0, *type = UINT32_MAX, *dedicated = true;   // (its own memory: not in a size class)
    return true;
}
uint64_t frame_no = 1;
uint64_t cap_bytes = 100;
uint64_t pool_cap() { return cap_bytes; }
bool reuse_on = true;
bool env_on_or(const char* name, int) { CHECK(!std::strcmp(name, "RX_VK_IMAGE_REUSE")); return reuse_on; }
namespace {   // (as in vk_texture.cpp: the pool's own names, beside mkwvk::target_pool's)
/* DEAD */
/* SWITCHES */
/* POOL */
/* PUT_TRIM */
Obj images[64];
void put(uint64_t key, uint64_t bytes) {
    Dead d{1, &images[++images_made % 64], &images[0], {}, {}};
    d.pool_key = key, d.bytes = bytes;
    pool_put(d);
}
}  // namespace
}  // namespace mkwvk
using namespace mkwvk;
int main() {
    /* MAIN */
    CHECK(st_pool_destroyed == (uint64_t)images_destroyed);   // (each image the trim gave back counted once)
    CHECK(st_pool_idle_out <= st_pool_destroyed && st_pool_destroyed <= st_pool_put);   // (the trace's pool columns, #1987's)
    std::printf("PASS (%llu reused, %llu made)\n", (unsigned long long)st_pool_reused, (unsigned long long)st_pool_made);
    return 0;
}
"""

ON = r"""
    // three dead targets of 60 bytes at present 10: 180 over a bound of 100
    frame_no = 10;
    put(1, 60), put(2, 60), put(3, 60);
    frame_no = 11;
    CHECK(pool_trim() == 0 && pool_n == 3);   // (in their grace: kept for the next presents' targets)
    frame_no = 14;
    CHECK(pool_trim() == 0 && pool_n == 3);   // (4 presents: still)
    frame_no = 15;
    CHECK(pool_trim() == 2 && pool_n == 1 && pool_bytes == 60 && images_destroyed == 2);   // (past it: the oldest go to the bound)
    // a newer one keeps its grace while an older one past it goes
    put(4, 60);   // (at 15)
    frame_no = 16;
    CHECK(pool_trim() == 1 && pool_n == 1 && pool_bytes == 60);   // (the one from 10 goes; 15's stays though 60 + 60 is over)
    // under the bound, the idle limit still takes one whatever is left of the grace
    frame_no = 15 + target_pool::kIdlePresents + 1;
    CHECK(pool_trim() == 1 && pool_n == 0);
    // VRAM short: no grace
    frame_no = 100;
    put(5, 60), put(6, 60);
    pool_pressure = 1;
    frame_no = 101;
    CHECK(pool_trim() == 2 && pool_n == 0);   // (the bound halved, 50: both over it, no grace)
    pool_pressure = 0;
"""

GRACE0 = r"""
    // RX_VK_TARGET_POOL_GRACE=0: no grace, even for what came in at this very present
    frame_no = 10;
    put(1, 60), put(2, 60), put(3, 60);
    CHECK(pool_trim() == 2 && pool_n == 1);
"""

GRACE_AT_IDLE = r"""
    // a grace not under the idle limit (8 = RX_VK_POOL_IDLE's 8, or the 4 default over RX_VK_POOL_IDLE=2): kept under it, so
    // the bound counts out an image as old as the idle limit
    const uint64_t idle = getenv("RX_VK_POOL_IDLE") ? 2 : target_pool::kIdlePresents;
    frame_no = 10;
    put(1, 60), put(2, 60), put(3, 60);
    frame_no = 10 + idle - 1;
    CHECK(pool_trim() == 0 && pool_n == 3);   // (in the grace, idle limit less one)
    frame_no = 10 + idle;
    CHECK(pool_trim() == 2 && pool_n == 1);   // (not idle yet, past the grace: the bound)
"""

CEILING = r"""
    // over twice the bound (200): the images in their grace go too, the oldest first, to that
    frame_no = 10;
    put(1, 60), put(2, 60), put(3, 60), put(4, 60);
    frame_no = 11;
    CHECK(pool_trim() == 1 && pool_n == 3 && pool_bytes == 180);
    CHECK(st_pool_over_peak == 80);   // (the most held over the bound after a trim, for the 600-present line)
"""

OFF = r"""
    reuse_on = false;
    frame_no = 10;
    put(1, 60), put(2, 60), put(3, 60);
    frame_no = 11;
    CHECK(pool_trim() == 2 && pool_n == 1);   // (RX_VK_IMAGE_REUSE=0: the bound counts every image, as before)
"""


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


POOL_SWITCHES = ("RX_VK_TARGET_POOL_GRACE", "RX_VK_POOL_IDLE", "RX_VK_IMAGE_REUSE")


def compiled(cxx, name, source, env=None):
    """Compiles and runs one case; its process has the pool's switches taken out of the environment (whatever their case on
    Windows), then `env` set. Returns what failed, or None"""
    child = {k: v for k, v in os.environ.items() if k.upper() not in POOL_SWITCHES}
    child.update(env or {})
    with tempfile.TemporaryDirectory(prefix="target-pool-grace-") as temp:
        src = Path(temp) / (name + ".cpp")
        exe = Path(temp) / (name + ".exe")   # (the name llvm-mingw writes on Windows; any name runs on Linux)
        src.write_text(source, encoding="utf-8")
        # (-Wno-unused-variable: the pool's counters the trim does not touch come with the cut, as pool_take_memory's)
        built = subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                                "-Wno-unused-variable", "-Wno-missing-field-initializers", "-I", str(ROOT / "gpu" / "vk"), str(src),
                                "-o", str(exe)], text=True, capture_output=True)
        if built.returncode:
            return "%s: does not compile: %s" % (name, built.stderr.strip()[-1500:])
        r = subprocess.run([str(exe)], text=True, capture_output=True, timeout=30, env=child)
        print(name + ": " + r.stdout, end="")
        if r.returncode:
            return "%s %s: %s" % (name, env or "", (r.stderr or "exit %d" % r.returncode).strip())
        return None


def default_cxx():
    """The C++ compiler with no --cxx: CXX, then the configured llvm-mingw (LONGSHOT_MINGW), then clang++, g++ or c++"""
    if os.environ.get("CXX"):
        return os.environ["CXX"]
    mingw = os.environ.get("LONGSHOT_MINGW")
    for name in ("clang++.exe", "clang++"):
        if mingw and os.path.isfile(os.path.join(mingw, "bin", name)):
            return os.path.join(mingw, "bin", name)
    return next(filter(None, map(shutil.which, ("clang++", "g++", "c++"))), "c++")


SWITCH_MAIN = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "gpu/vk/compat/longshot_env.h"
static void logf(const char*, ...) {}
@STUBS@
@FN@
int main(int, char** argv) {
    const long long first = (long long)(@CALL@);
#ifdef _WIN32
    _putenv_s(argv[1], argv[2]);
#else
    setenv(argv[1], argv[2], 1);
#endif
    const long long again = (long long)(@CALL@);   // (read once: the variable changed after the first read changes nothing)
    std::printf("%lld %lld\n", first, again);
    return 0;
}
"""
KILL_ON = ((None, 1), ("0", 0), ("1", 1), ("2", 1), ("off", 0))      # (unset: on; 0 or off: off; any other value: on)
ATTEMPT_OFF = ((None, 0), ("0", 0), ("1", 1), ("2", 1), ("off", 0))   # (unset: off)


def check_switch_read(cxx, source, marker, call, name, cases, stubs=""):
    """The switch as the source reads it (cut with srccut), each case in a fresh process with the variable unset or set in
    the child's environment, twice (a repeat); the variable flipped after the first read must not change the answer"""
    root = Path(__file__).resolve().parents[1]
    fn = srccut.block((root / source).read_text(encoding="utf-8"), marker)
    with tempfile.TemporaryDirectory(prefix="switch-") as tmp:
        cpp, exe = Path(tmp) / "switch.cpp", Path(tmp) / "switch.exe"
        cpp.write_text(SWITCH_MAIN.replace("@STUBS@", stubs).replace("@FN@", fn).replace("@CALL@", call), encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-I", str(root), str(cpp), "-o", str(exe)], check=True)
        for value, want in cases:
            env = {k: v for k, v in os.environ.items() if k.upper() != name}
            if value is not None:
                env[name] = value
            for _ in range(2):
                out = subprocess.run([str(exe), name, "0" if want else "1"], env=env, capture_output=True, text=True,
                                     check=True).stdout.split()
                if out != [str(want), str(want)]:
                    raise SystemExit("%s=%r: read %s, want %d at both reads (fresh process, read once)" % (name, value, out, want))
    print("PASS: %s read once: %s" % (name, ", ".join("unset" if v is None else v for v, _ in cases)))


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default=None)
    a = p.parse_args()
    a.cxx = a.cxx or default_cxx()
    check_switch_read(a.cxx, "gpu/vk/vk_texture.cpp", "bool image_reuse_on() {", "image_reuse_on()", "RX_VK_IMAGE_REUSE", KILL_ON)
    check_switch_read(a.cxx, "gpu/vk/vk_texture.cpp", "uint64_t pool_grace() {", "pool_grace()", "RX_VK_TARGET_POOL_GRACE", ((None, 4), ("0", 0), ("8", 8), ("abc", 4), ("-3", 0), ("99999999999999999999", 1024)))
    tex = (ROOT / "gpu" / "vk" / "vk_texture.cpp").read_text(encoding="utf-8")
    switches = block(tex, "bool image_reuse_on() {") + "\n" + block(tex, "uint64_t pool_grace() {")
    pool = between(tex, "struct Pooled {", "bool compact_on() {") + "uint64_t images_made = 0;\n"
    put_trim = (block(tex, "void pool_unindex(std::list<Pooled>::iterator it)") + "\n"
                + block(tex, "void pool_destroy(Pooled& p)") + "\n" + block(tex, "void pool_put(Dead& d) {") + "\n"
                + block(tex, "size_t pool_trim()"))
    base = (FIXTURE.replace("/* DEAD */", block(tex, "struct Dead {") + ";").replace("/* SWITCHES */", switches)
            .replace("/* POOL */", pool).replace("/* PUT_TRIM */", put_trim))
    fails = [f for f in (
        compiled(a.cxx, "pool_grace", base.replace("/* MAIN */", ON)),
        compiled(a.cxx, "pool_grace_0", base.replace("/* MAIN */", GRACE0), {"RX_VK_TARGET_POOL_GRACE": "0"}),
        compiled(a.cxx, "pool_grace_at_idle", base.replace("/* MAIN */", GRACE_AT_IDLE), {"RX_VK_TARGET_POOL_GRACE": "8"}),
        compiled(a.cxx, "pool_grace_idle_2", base.replace("/* MAIN */", GRACE_AT_IDLE), {"RX_VK_POOL_IDLE": "2"}),
        compiled(a.cxx, "pool_grace_ceiling", base.replace("/* MAIN */", CEILING)),
        compiled(a.cxx, "pool_grace_off", base.replace("/* MAIN */", OFF), {"RX_VK_TARGET_POOL_GRACE": "4"}),
    ) if f]
    for f in fails:
        print("FAIL: " + f)
    if fails:
        raise SystemExit(1)
    print("PASS: RX_VK_IMAGE_REUSE, RX_VK_TARGET_POOL_GRACE")


if __name__ == "__main__":
    main()
