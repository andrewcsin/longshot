"""The CRC-32 kernel (gpu/asm/crc32.S lsasm_crc32) is the C it replaced, bit for bit, and the zip and the PNGs call it.

lsasm_crc32 (pipeline_share.h's zip, vk_replay.cpp's PNG chunks) against that C copied here: every length 0-4096 at all 8
alignments with the CRCs chained, large buffers, a buffer in pieces (a PNG's chunk is its type, then its data, from the
type's CRC), the known answer, and no byte read before or after the buffer (guard pages on both sides). At every level
the kit builds (SSE2, AVX2), each convention (tests/asm_kit.py), and with PCLMULQDQ (the folding body, on at
-march=native) where this CPU has it, which clang also assembles for ELF and COFF. Then the source: the zip and write_png
call the kernel with the inversions they had, and the C crc32 is left in neither.

python -I -B tests/test_asm_crc32.py --cxx <compiler>
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import asm_kit
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = asm_kit.ROOT

FIXTURE = r'''
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "gpu/asm/crc32.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

// ---- the C the kernel replaced ----
uint32_t crc32(const uint8_t* p, size_t n, uint32_t c = 0xFFFFFFFFu) {   // (vk_replay.cpp)
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> out{};
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t k = i;
            for (int j = 0; j < 8; j++) k = k & 1 ? 0xEDB88320u ^ (k >> 1) : k >> 1;
            out[i] = k;
        }
        return out;
    }();
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c;
}

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint8_t next_byte() {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return (uint8_t)(rng >> 24);
}
static void fill(uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; i++) p[i] = next_byte();
}
// (each result is the next call's CRC: the callers chain them, and a wrong one shows in every later one)
static void same(const uint8_t* p, size_t n, uint32_t& s) {
    const uint32_t c = lsasm_crc32(p, n, s), rc = crc32(p, n, s);
    if (c != rc) {
        std::fprintf(stderr, "n %zu at %u: crc %08x/%08x\n", n, (unsigned)((uintptr_t)p & 63), c, rc);
        std::exit(1);
    }
    s = c;
}
// (pages with no access on both sides of [lo, hi): a read before or after the buffer faults)
static uint8_t* guarded(size_t bytes, size_t* page_out) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const size_t page = si.dwPageSize;
    const size_t inner = (bytes + page - 1) / page * page;
    uint8_t* base = (uint8_t*)VirtualAlloc(nullptr, inner + 2 * page, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    CHECK(base);
    DWORD old;
    CHECK(VirtualProtect(base + page, inner, PAGE_READWRITE, &old));
#else
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    const size_t inner = (bytes + page - 1) / page * page;
    uint8_t* base = (uint8_t*)mmap(nullptr, inner + 2 * page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(base != MAP_FAILED);
    CHECK(mprotect(base + page, inner, PROT_READ | PROT_WRITE) == 0);
#endif
    *page_out = inner;
    return base + page;
}

int main() {
    // the known answer: CRC-32 of "123456789"; nothing leaves the CRC as it was
    CHECK((lsasm_crc32("123456789", 9, 0xFFFFFFFFu) ^ 0xFFFFFFFFu) == 0xCBF43926u);
    CHECK(lsasm_crc32("", 0, 0x12345678u) == 0x12345678u);

    // every length to 4096 at each alignment, the CRCs chained through all of them
    alignas(64) static uint8_t small[4096 + 64];
    fill(small, sizeof small);
    uint32_t s = 0xFFFFFFFFu;
    for (size_t n = 0; n <= 4096; n++)
        for (unsigned a = 0; a < 8; a++) same(small + a, n, s);
    // the CRC's other end: 0
    for (size_t n = 0; n <= 300; n++) {
        uint32_t e = 0;
        same(small + (n & 7), n, e);
    }

    // large buffers, whole and in pieces (a PNG's chunk is its type, then its data, from the type's CRC)
    std::vector<uint8_t> big((16u << 20) + 64);
    fill(big.data(), big.size());
    for (const size_t n : {(size_t)65536, (size_t)(1u << 20) + 13, (size_t)(4u << 20) + 7, (size_t)(16u << 20) + 61})
        for (unsigned a : {0u, 3u}) same(big.data() + a, n, s);
    {
        const size_t n = (3u << 20) + 5;
        const uint8_t* p = big.data() + 1;
        uint32_t c = 0xFFFFFFFFu;
        for (size_t at = 0, k = 1; at < n; k = k * 7 % 9973 + 1) {
            const size_t piece = k < n - at ? k : n - at;
            c = lsasm_crc32(p + at, piece, c);
            at += piece;
        }
        CHECK(c == crc32(p, n));
    }

    // nothing read outside the buffer: each length ending on a no-access page, and each starting right after one
    size_t inner = 0;
    uint8_t* g = guarded(8192, &inner);
    fill(g, inner);
    for (size_t n = 0; n <= 4096 + 80; n++) {
        same(g + inner - n, n, s);
        same(g, n, s);
    }
    std::printf("crc32: lengths 0-4096 at 8 alignments, chained; large and in pieces; guard pages: same as the C\n");
    return 0;
}
'''


def check_source():
    share = (ROOT / "gpu/vk/pipeline_share.h").read_text(encoding="utf-8")
    zip_ = block(share, "inline std::string zip(", where="gpu/vk/pipeline_share.h")
    if "lsasm_crc32(e.data.data(), e.data.size(), 0xFFFFFFFFu) ^ 0xFFFFFFFFu" not in zip_:
        raise SystemExit("pipeline_share.h zip: the entries' CRC-32 is not lsasm_crc32's, inverted on both sides")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    png = block(replay, "bool write_png(", where="gpu/vk/vk_replay.cpp")
    if "be32(lsasm_crc32(d, n, lsasm_crc32(type, 4, 0xFFFFFFFFu)) ^ 0xFFFFFFFFu);" not in png:
        raise SystemExit("vk_replay.cpp write_png: a chunk's CRC-32 is not lsasm_crc32's over its type and then its data")
    for path, text, c in (("gpu/vk/pipeline_share.h", share, "inline uint32_t crc32("),
                          ("gpu/vk/vk_replay.cpp", replay, "uint32_t crc32(const uint8_t*")):
        if c in text:
            raise SystemExit(path + ": the C crc32 is back beside lsasm_crc32")


def cpu_has(cxx, work, feature):
    """Whether this CPU has feature (__builtin_cpu_supports; PCLMULQDQ works on the xmm state every x86-64 OS saves), a
    probe built for the baseline so that it runs anywhere"""
    probe = Path(work) / ("probe_%s.cpp" % feature)
    exe = probe.with_suffix(".exe" if asm_kit.WINDOWS else "")
    probe.write_text('int main() { __builtin_cpu_init(); return __builtin_cpu_supports("%s") ? 0 : 1; }\n' % feature,
                     encoding="utf-8")
    subprocess.run([cxx, "-march=x86-64", str(probe), "-o", str(exe)], check=True)
    status = subprocess.run([str(exe)]).returncode
    if status not in (0, 1):
        raise SystemExit("FAIL: the %s probe ended with %#x, which is no answer" % (feature, status & 0xFFFFFFFF))
    return status == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cxx", default=os.environ.get("CXX") or "g++", help="the C++ compiler (default: CXX, else g++)")
    parser.add_argument("--clang", help="the clang of the cross assembly (default: beside --cxx, else on PATH)")
    args = parser.parse_args()
    check_source()
    if not asm_kit.x86_64():
        print("SKIP: not an x86-64 host")
        return
    crc_s = ROOT / "gpu/asm/crc32.S"
    with tempfile.TemporaryDirectory(prefix="asm-crc32-") as tmp:
        work = Path(tmp)
        asm_kit.run_fixture(args.cxx, "asm_crc32", FIXTURE, [crc_s], work, clang=args.clang)
        # (the PCLMULQDQ body: in no level of the kit's, x86-64-v3 has no PCLMULQDQ; on with -march=native)
        levels = [("x86-64", "pclmul")]
        clang = asm_kit.find_clang(args.cxx, args.clang)   # (run_fixture failed already when there is none)
        if clang:
            for target in ("x86_64-linux-gnu", "x86_64-w64-windows-gnu"):
                for march in ("x86-64", "x86-64-v3"):
                    subprocess.run([clang, "--target=" + target, "-march=" + march, "-mpclmul", "-x", "assembler-with-cpp",
                                    "-c", str(crc_s), "-o", str(work / ("cross_pclmul_%s_%s.o" % (target.split("-")[1], march)))],
                                   check=True)
            print("PASS asm_crc32: 4 clang assemblies with PCLMULQDQ (ELF and COFF, both levels)")
        if not cpu_has(args.cxx, work, "pclmul"):
            print("note: this CPU has no PCLMULQDQ: the folding body was assembled, not run")
            return
        if asm_kit.runs_v3(args.cxx, work):
            levels.append(("x86-64-v3", "avx2_pclmul"))
        for march, level in levels:
            for conv, defines in asm_kit.conventions():
                exe = asm_kit.build(args.cxx, work / "asm_crc32.cpp", [crc_s], work / ("asm_crc32_%s_%s" % (level, conv)), march,
                                    defines + ["-mpclmul"])
                r = subprocess.run([str(exe)], capture_output=True, text=True)
                sys.stdout.write(r.stdout)
                if r.returncode:
                    sys.stderr.write(r.stderr)
                    raise SystemExit("FAIL asm_crc32 (%s, %s): exit %d" % (level, conv, r.returncode))
                print("PASS asm_crc32 (%s, %s)" % (level, conv))


if __name__ == "__main__":
    main()
