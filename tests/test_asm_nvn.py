"""The NVN layer's kernel (host/asm/nvn.S) makes the submit walk do what the C walk it replaced did.

resolve_deferred as host/nvn_native.c has it (cut out of the source with tests/srccut.py) twice: its x86-64 path, with
lsasm_nvn_resolve, against its C path (the one other CPUs keep, its `defined(__x86_64__)` taken as false), on copies of
the same streams over the same guest window (its bytes differ at every
address): the same stream bytes after the walk and the same end (returned, or the same die message). Streams of every
op; deferred binds with a source and without one, with counts of 0, in range, at the limits (32 handles, 16 ranges),
past them and negative; binds whose copy reaches past their record, over the records after it (those are read as the
copy left them); sources outside the window, at its end and reaching past it (gw dies after the copies before it);
malformed records (size 0 to 7, not a multiple of 8, op at or past NOP_COUNT_) anywhere. The kernel alone against a C
model of it from every record of streams: the same record returned and the same bytes copied, at windows that end
inside a source too.

python -I -B tests/test_asm_nvn.py --cxx <compiler>
"""
import argparse
import os
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import asm_kit
from srccut import block, between

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

# (resolve_deferred's C path, the walk before lsasm_nvn_resolve and the one other CPUs keep: cut from the source in main)

FIXTURE = r'''
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#define _Static_assert static_assert   // (the C sources' asserts, rx_nvn.h's too)
#include "gpu/render/rx_nvn.h"
#include "host/asm/nvn.h"

static std::vector<uint8_t> guest(1 << 16);   // (the guest window)
#define GP(a) ((void *)(guest.data() + (uint64_t)(a)))
#define HOS_SPACE_END ((uint64_t)guest.size())
struct Died { std::string msg; };
[[noreturn]] static void die(const char *fmt, ...) {
    char b[200];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    throw Died{b};
}
static void *gw(uint64_t a, uint64_t n) {
    if (a > guest.size() || n > guest.size() - a) die("guest memory %#llx + %#llx is outside the guest window", (unsigned long long)a, (unsigned long long)n);
    return guest.data() + a;
}

@REFERENCE@
static long kernel_walks;   // (the x86-64 path's calls of the kernel: it must walk with it)
static uint8_t *counted_resolve(uint8_t *p, const lsasm_nvn_walk *w) { kernel_walks++; return lsasm_nvn_resolve(p, w); }
#define lsasm_nvn_resolve counted_resolve
@CUT@
#undef lsasm_nvn_resolve

static uint64_t rs = 0x2545F4914F6CDD1Dull;
static uint64_t rnd() { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static int fails;
static int n_corrupt, n_outside, n_past;   // (the ends and paths the streams took: each must be seen)
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); if (++fails > 20) std::exit(1); } } while (0)

struct Out { std::vector<uint8_t> stream; std::string died; };
static Out run(const std::vector<uint8_t> &s, bool ref) {
    Out o;
    o.stream = s;
    try {
        if (ref) reference_resolve(o.stream.data());
        else resolve_deferred(o.stream.data());
    } catch (const Died &d) {
        o.died = d.msg;
    }
    return o;
}

static const uint32_t binds[] = {NOP_BIND_TEX, NOP_BIND_IMG, NOP_BIND_SAMP, NOP_BIND_BUFS};
// (a record: size bytes, its header saying `says` (another size: a malformed one))
static void put(std::vector<uint8_t> &s, uint32_t op, uint32_t size, int64_t says = -1) {
    const size_t at = s.size();
    s.resize(at + (size < 8 ? 8 : size));
    for (size_t i = at + 8; i < s.size(); i++) s[i] = (uint8_t)rnd();
    nvn_op_hdr h = {op, says < 0 ? size : (uint32_t)says};
    std::memcpy(&s[at], &h, 8);
}
// (a bind's count and source: its payload's n, the third int32 of a handles' bind and the fourth of a buffers' one)
static void set_bind(std::vector<uint8_t> &s, size_t at, uint32_t op, int32_t n, uint64_t src) {
    std::memcpy(&s[at + 8 + (op == NOP_BIND_BUFS ? offsetof(nvn_p_bind_bufs, n) : offsetof(nvn_p_bind_handles, n))], &n, 4);
    std::memcpy(&s[at + 8 + offsetof(nvn_p_bind_handles, src)], &src, 8);
}
// (a bind: src 0 or in the window or out of it, n anything, the record its size or smaller: a copy past it)
static void put_bind(std::vector<uint8_t> &s, uint32_t op, int kind) {
    const bool bufs = op == NOP_BIND_BUFS;
    const int lim = bufs ? 16 : 32, unit = bufs ? 16 : 8;
    int32_t n = (int32_t)(rnd() % (lim + 1));
    if (rnd() % 10 == 0) n = (int32_t)(rnd() % 3) ? lim + 1 + (int32_t)(rnd() % 8) : -(int32_t)(rnd() % 4) - 1;
    if (rnd() % 10 == 0) n = 0;
    uint32_t size = 8 + 24 + (uint32_t)(n > 0 && n <= lim ? n : 1) * unit;
    if (kind == 1) size = 8 + 24 + 8 * (uint32_t)(rnd() % 3);   // (smaller than its copy: the copy reaches past it)
    size = (size + 7) & ~7u;
    const size_t at = s.size();
    put(s, op, size);
    uint64_t src = rnd() % 3 ? 16 * (rnd() % 1024) : 0;
    if (kind == 2) src = guest.size() - 8 * (rnd() % 4);   // (out of the window, or ending past it)
    set_bind(s, at, op, n, src);
    n_past += kind == 1 && src && n > 0 && n <= lim && 8 + 24 + (uint32_t)(n * unit) > size;
}
static std::vector<uint8_t> stream(int records, int mode) {
    std::vector<uint8_t> s;
    put(s, NOP_BEGIN, 8);
    for (int i = 0; i < records; i++) {
        const uint64_t r = rnd() % 100;
        if (mode == 1 || r < 35) put_bind(s, binds[rnd() % 4], rnd() % 25 == 0 ? 1 : rnd() % 200 == 0 ? 2 : 0);
        else if (r < 37 && mode == 2) {   // (malformed)
            const int k = (int)(rnd() % 3);   // (size under 8, size not a multiple of 8, op past the last)
            const uint32_t op = k == 2 ? NOP_COUNT_ + (uint32_t)(rnd() % 3) : 1 + (uint32_t)(rnd() % (NOP_COUNT_ - 1));
            if (k == 0) put(s, op, 8, (int64_t)(rnd() % 8));
            else put(s, op, 16, k == 1 ? 8 + 8 * (uint32_t)(rnd() % 4) + 1 + (uint32_t)(rnd() % 7) : 16);
        } else {
            uint32_t op;
            do op = 1 + (uint32_t)(rnd() % (NOP_COUNT_ - 1)); while (op == NOP_BIND_TEX || op == NOP_BIND_IMG || op == NOP_BIND_SAMP || op == NOP_BIND_BUFS);
            put(s, op, 8 * (1 + (uint32_t)(rnd() % 40)));
        }
    }
    put(s, NOP_END, 8);
    s.resize(s.size() + 1024, 0xEE);   // (room for a copy past the last record, and a wrong walk's overrun)
    return s;
}
static void same(const std::vector<uint8_t> &s, const char *what, int k) {
    const Out a = run(s, true), b = run(s, false);
    CHECK(a.stream == b.stream, "%s %d: the stream differs after the walk", what, k);
    CHECK(a.died == b.died, "%s %d: end '%s' vs '%s'", what, k, a.died.c_str(), b.died.c_str());
    n_corrupt += a.died.rfind("corrupt", 0) == 0;
    n_outside += a.died.rfind("guest memory", 0) == 0;
}

// (the kernel's contract, in C: the record it stops at, the plain copies made on the way)
static uint8_t *model(uint8_t *p, const lsasm_nvn_walk &w) {
    for (;;) {
        nvn_op_hdr h;
        std::memcpy(&h, p, 8);
        if (h.size < 8 || (h.size & 7) || h.op == 0 || h.op >= w.count) return p;
        uint64_t src;
        std::memcpy(&src, p + 24, 8);
        if ((w.binds >> h.op & 1) && src) {
            int32_t n;
            std::memcpy(&n, p + (h.op == w.bufs_op ? 20 : 16), 4);
            const int32_t lim = h.op == w.bufs_op ? 16 : 32;
            if (n > 0 && n <= lim) {
                const uint64_t bytes = (uint64_t)n * (h.op == w.bufs_op ? 16 : 8);
                if (32 + bytes > h.size || src >= w.end || bytes > w.end - src) return p;
                std::memcpy(p + 32, w.base + src, bytes);
            }
        }
        p += h.size;
    }
}

int main() {
    for (size_t i = 0; i < guest.size(); i++) guest[i] = (uint8_t)((i * 0x9E3779B97F4A7C15ull) >> 56);
    int streams = 0;
    for (int k = 0; k < 3000; k++) same(stream((int)(rnd() % 300), 0), "mixed", k), streams++;
    for (int k = 0; k < 400; k++) same(stream((int)(rnd() % 300), 2), "malformed", k), streams++;
    for (int k = 0; k < 300; k++) same(stream(60 + (int)(rnd() % 140), 1), "binds in a row", k), streams++;
    // (runs of 1 to 200 deferred binds, every bind op, with draws between or not, then END or a malformed record)
    for (int count : {1, 63, 64, 65, 127, 128, 129, 200})
        for (int tail = 0; tail < 3; tail++) {
            std::vector<uint8_t> s;
            put(s, NOP_BEGIN, 8);
            for (int i = 0; i < count; i++) {
                const size_t at = s.size();
                put(s, binds[i % 4], 8 + 24 + 16);
                set_bind(s, at, binds[i % 4], 1, 64 + 16 * (uint64_t)i);
                if (tail == 2 && i % 7 == 3) put(s, NOP_DRAW, 40);
            }
            if (tail == 1) put(s, NOP_COUNT_, 8);
            put(s, NOP_END, 8);
            s.resize(s.size() + 256, 0);
            same(s, "run of binds", count * 3 + tail);
            streams++;
        }
    // (the kernel alone, from every record of some streams; windows that end inside a source too)
    const uint64_t binds_ops = 1ull << NOP_BIND_TEX | 1ull << NOP_BIND_IMG | 1ull << NOP_BIND_SAMP | 1ull << NOP_BIND_BUFS;
    int calls = 0;
    for (int k = 0; k < 60; k++) {
        const std::vector<uint8_t> s = stream((int)(rnd() % 120), k % 3);
        std::vector<size_t> recs;
        for (size_t at = 0;;) {
            nvn_op_hdr h;
            std::memcpy(&h, &s[at], 8);
            recs.push_back(at);
            if (h.size < 8 || (h.size & 7) || h.op == 0 || h.op >= NOP_COUNT_) break;
            at += h.size;
        }
        for (size_t at : recs) {
            const uint64_t ends[] = {guest.size(), 0, 16 * (rnd() % 1024) + rnd() % 300};
            const uint64_t opsets[] = {binds_ops, 0, ~0ull & ~1ull, 1ull << NOP_BIND_BUFS};
            const lsasm_nvn_walk w = {guest.data(), ends[calls % 3], opsets[calls / 3 % 4], (uint32_t)NOP_BIND_BUFS,
                                      calls % 5 ? (uint32_t)NOP_COUNT_ : (uint32_t)(1 + rnd() % NOP_COUNT_)};
            std::vector<uint8_t> a = s, b = s;
            const size_t ra = (size_t)(model(a.data() + at, w) - a.data()), rb = (size_t)(lsasm_nvn_resolve(b.data() + at, &w) - b.data());
            CHECK(ra == rb && a == b, "kernel from record %zu (end %llu, ops %llx, count %u): stopped at %zu vs %zu, bytes %s", at,
                  (unsigned long long)w.end, (unsigned long long)w.binds, w.count, ra, rb, a == b ? "same" : "differ");
            calls++;
        }
    }
    CHECK(n_corrupt > 100 && n_outside > 20 && n_past > 100, "too few malformed ends (%d), sources outside (%d) or copies past "
          "their record (%d)", n_corrupt, n_outside, n_past);
    CHECK(kernel_walks >= streams, "resolve_deferred's x86-64 path walked with the kernel %ld times for %d streams",
          kernel_walks, streams);
    if (fails) return 1;
    std::printf("resolve_deferred: %d streams as the C walk left them (stream bytes, end; %d died malformed, %d at a "
                "source outside the window, %d binds copied past their record); kernel: %d calls as its model\n",
                streams, n_corrupt, n_outside, n_past, calls);
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX") or "g++", help="the C++ compiler (default: CXX, else g++)")
    parser.add_argument("--clang", help="the clang of the cross assembly (default: beside --cxx, else on PATH)")
    args = parser.parse_args()
    if not asm_kit.x86_64():
        print("SKIP: not an x86-64 host")
        return
    nvn = (asm_kit.ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    walk = block(nvn, "static void resolve_deferred(")
    if "defined(__x86_64__)" not in walk:
        raise SystemExit("FAIL: nvn_native.c resolve_deferred has no x86-64 path to take both ways")
    asserts = between(nvn, "_Static_assert(NOP_END == 0", "#endif\nstatic void resolve_deferred(")   # (the layout's asserts)
    cut = asserts + walk.replace("defined(__x86_64__)", "1")
    reference = walk.replace("defined(__x86_64__)", "0").replace("static void resolve_deferred(", "static void reference_resolve(", 1)
    fixture = FIXTURE.replace("@REFERENCE@", reference).replace("@CUT@", cut)
    with tempfile.TemporaryDirectory(prefix="asm-nvn-") as tmp:
        asm_kit.run_fixture(args.cxx, "asm_nvn", fixture, [asm_kit.ROOT / "host/asm/nvn.S"], tmp, clang=args.clang)


if __name__ == "__main__":
    main()
