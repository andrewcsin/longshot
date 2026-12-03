// The replay's cases that read through a pointer a record holds (gpu/vk/vk_replay.cpp: NOP_SET_RT, NOP_BIND_PROGRAM, the
// copies and NOP_CLEAR_TEX), cut from the source into a switch over a stub state; run by tests/test_record_pointers.py.
// A program must lie wholly in the guest window, a texture copy wholly in the render arena (both aligned): any other
// pointer is taken as none, and a copy or clear naming one is not made. Each case is its own run: a pointer read
// through crashes it.
#include "gpu/render/rx_nvn.h"
#include "gpu/render/render_arena.h"
#include "gpu/vk/stream_check.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/mman.h>
using namespace mkwvk;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: failed: %s\n", name.c_str(), __LINE__, #x); std::exit(1); } } while (0)
static std::string name;

constexpr uint64_t kGuestBase = 0x100000000000ull, kGuestSize = 1ull << 39;
static uint8_t* guest_base() { return (uint8_t*)(uintptr_t)kGuestBase; }
static uint64_t guest_size() { return kGuestSize; }
static const struct Host { uint8_t* (*guest_base)(); uint64_t (*guest_size)(); } host_table{guest_base, guest_size}, *host = &host_table;

struct NvnState { nvn_prog prog{}; bool has_prog = false; uint64_t bind_gen = 0; nvn_p_set_rt rt{}; uint64_t rt_serial = 0; };
typedef int VkCommandBuffer;
static int copies, clears;
static void copy_b2t(VkCommandBuffer, NvnState&, const nvn_p_copy_bt& p, bool) { copies++; if (p.tex) (void)*(volatile const uint32_t*)p.tex; }
static void copy_t2t(VkCommandBuffer, NvnState&, const nvn_p_copy_tt& p) {
    copies++;
    if (p.src) (void)*(volatile const uint32_t*)p.src;
    if (p.dst) (void)*(volatile const uint32_t*)p.dst;
}
static void clear_tex(VkCommandBuffer, NvnState&, const nvn_p_clear_tex& p) { clears++; if (p.tex) (void)*(volatile const uint32_t*)p.tex; }
template <class T> static T payload(const uint8_t* a, uint32_t) { T v{}; std::memcpy(&v, a, sizeof v); return v; }

static void run(NvnState& s, uint32_t op, const void* rec) {
    VkCommandBuffer cmd = 0;
    const uint8_t* a = (const uint8_t*)rec;
    const uint32_t avail = 4096;
    switch (op) {
/* CASES */
    default: break;
    }
    (void)cmd, (void)a, (void)avail;
}

int main(int argc, char** argv) {
    name = argc > 1 ? argv[1] : "";
    // (the guest window and the arena where a run has them; the arena's top past one page of texture copies)
    if (mmap(guest_base(), kGuestSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE,
             -1, 0) != guest_base() ||
        mmap((void*)(uintptr_t)RENDER_ARENA_BASE, RENDER_ARENA_HEAD + 8192, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != (void*)(uintptr_t)RENDER_ARENA_BASE)
        return 2;
    RENDER_ARENA->top = RENDER_ARENA_HEAD + 4096;
    const nvn_tex* pin = (const nvn_tex*)(uintptr_t)(RENDER_ARENA_BASE + RENDER_ARENA_HEAD + 128);
    const nvn_tex* past_top = (const nvn_tex*)(uintptr_t)(RENDER_ARENA_BASE + RENDER_ARENA_HEAD + 4096 - 16);
    const nvn_tex* in_head = (const nvn_tex*)(uintptr_t)(RENDER_ARENA_BASE + 64);
    const nvn_tex* unaligned = (const nvn_tex*)(uintptr_t)(RENDER_ARENA_BASE + RENDER_ARENA_HEAD + 129);
    const nvn_tex* unmapped = (const nvn_tex*)(uintptr_t)0x10;   // (no memory there: read, the run crashes)
    const nvn_tex* guest_tex = (const nvn_tex*)(guest_base() + 0x1040000000ull);   // (a texture copy is never guest memory)
    nvn_prog* prog = (nvn_prog*)(guest_base() + 0x1040001000ull);
    prog->nstage = 2, prog->serial = 77;
    NvnState s;
    if (name == "rt") {
        nvn_p_set_rt r{};
        r.n = 3, r.color[0] = pin, r.color[1] = unmapped, r.color[2] = guest_tex, r.color[7] = past_top, r.depth = in_head;
        run(s, NOP_SET_RT, &r);
        CHECK(s.rt.color[0] == pin && !s.rt.color[1] && !s.rt.color[2] && !s.rt.color[7] && !s.rt.depth && s.rt_serial == 1);
        r = {}, r.n = 1, r.color[0] = unaligned, r.depth = pin;
        run(s, NOP_SET_RT, &r);
        CHECK(!s.rt.color[0] && s.rt.depth == pin);
    } else if (name == "program") {
        nvn_p_bind_program b{prog, 3};
        run(s, NOP_BIND_PROGRAM, &b);
        CHECK(s.has_prog && s.prog.serial == 77);
        b.prog = (const nvn_prog*)unmapped;
        run(s, NOP_BIND_PROGRAM, &b);
        CHECK(!s.has_prog);
        b.prog = (const nvn_prog*)pin;   // (a program is guest memory, never the arena)
        run(s, NOP_BIND_PROGRAM, &b);
        CHECK(!s.has_prog);
        b.prog = (const nvn_prog*)(guest_base() + kGuestSize - sizeof(nvn_prog) + 8);   // (runs past the window's end)
        run(s, NOP_BIND_PROGRAM, &b);
        CHECK(!s.has_prog);
        b.prog = (const nvn_prog*)((const uint8_t*)prog + 4);   // (not aligned)
        run(s, NOP_BIND_PROGRAM, &b);
        CHECK(!s.has_prog);
    } else if (name == "copies") {
        nvn_p_copy_bt c{};
        c.tex = pin;
        run(s, NOP_COPY_B2T, &c), run(s, NOP_COPY_T2B, &c);
        CHECK(copies == 2);
        c.tex = unmapped;
        run(s, NOP_COPY_B2T, &c), run(s, NOP_COPY_T2B, &c);
        c.tex = guest_tex;
        run(s, NOP_COPY_B2T, &c);
        CHECK(copies == 2);
        nvn_p_copy_tt t{};
        t.src = pin, t.dst = pin;
        run(s, NOP_COPY_T2T, &t);
        CHECK(copies == 3);
        t.dst = unmapped;
        run(s, NOP_COPY_T2T, &t);
        t.dst = pin, t.src = past_top;
        run(s, NOP_COPY_T2T, &t);
        CHECK(copies == 3);
    } else if (name == "clear") {
        nvn_p_clear_tex c{};
        c.tex = pin;
        run(s, NOP_CLEAR_TEX, &c);
        CHECK(clears == 1);
        c.tex = unmapped;
        run(s, NOP_CLEAR_TEX, &c);
        c.tex = in_head;
        run(s, NOP_CLEAR_TEX, &c);
        CHECK(clears == 1);
    } else {
        std::fprintf(stderr, "unknown case %s\n", name.c_str());
        return 2;
    }
    return 0;
}
