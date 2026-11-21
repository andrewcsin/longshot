"""The hand-written kernels' calling-convention and unwind macros (gpu/asm/lsasm.h) keep both conventions.

Probes (tests/asm_abi_probe.S) written with the macros take six arguments, push callee-saved registers, save xmm6-xmm15
and clobber everything; a harness calls them with every callee-saved register set to its own value. Checked, in the host's
convention and (Windows) in the System V one through sysv_abi: all six arguments arrive, a Win64 kernel of one argument
called on a stack that ends at its 32-byte home area (all such a call owes) reads no stack slot it was not passed, every
callee-saved register comes back, a table in LSASM_RODATA is read RIP-relative, and on Windows a fault inside a kernel
unwinds through its SEH data to the caller with the registers restored, both by hand and by Windows' own dispatch to a
caller's __except built with the game's -fms-extensions (what guarded_copy's __try needs, gpu/vk/vk_memory.cpp). On
Windows each probe is also run one instruction at a time (the trap flag) and every step unwound by Windows' own unwinder,
as a sampler stopping the thread there does (host/mkw_glue.c): it must give the caller, its stack pointer and the whole
nonvolatile state (rsi, rdi and xmm6-xmm15 too in Win64), in the epilogue too, which Windows takes only as one add to
rsp, pops and the ret (a vzeroupper before the ret, or xmm restores after a first add, failed this). On Linux a probe
stopped in its body, its scratch and padding in place, is unwound by the system's unwinder through the DWARF CFI to its
caller, with the callee-saved registers. The body runs with rsp 16-byte aligned (Win64 asks it of a function with a
frame), with an even and an odd count of pushes, and a frame over a page (4096 bytes) stops the assembly: no store of it
can skip Windows' stack guard page. clang's assembler takes the macros for ELF and COFF.

python -I -B tests/test_asm_abi.py [--cxx <compiler>] [--clang <clang>]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import asm_kit

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

FIXTURE = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "gpu/asm/lsasm.h"
#ifdef _WIN32
#include <windows.h>
#include <cstring>
#endif
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
typedef uint64_t (LSASM_ABI *Fn)(uint64_t);
extern "C" LSASM_ABI uint64_t lsasm_probe_args(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" LSASM_ABI uint64_t lsasm_probe_clobber(uint64_t);
extern "C" LSASM_ABI uint64_t lsasm_probe_fault(uint64_t);
extern "C" LSASM_ABI uint64_t lsasm_probe_align0(uint64_t);
extern "C" LSASM_ABI uint64_t lsasm_probe_align1(uint64_t);
extern "C" LSASM_ABI uint64_t lsasm_probe_align2(uint64_t);
extern "C" LSASM_ABI uint64_t lsasm_probe_table(uint64_t);
extern "C" LSASM_ABI uint64_t lsasm_probe_harness(Fn fn, uint64_t arg, uint64_t* result);
#ifdef LSASM_WIN64
extern "C" uint64_t lsasm_probe_on_stack(Fn fn, uint64_t arg, void* top);
#endif
#ifndef _WIN32
// (Linux: a probe stopped in its body, with its scratch and padding, is unwound through its DWARF CFI by the system's
// unwinder, as a profiler or a debugger stopping a kernel does: to the probe's call, then to the harness's, with the
// callee-saved registers the harness set. The probe calls lsasm_unwind_check from its body to be stopped there)
#include <unwind.h>
extern "C" uint64_t lsasm_probe_unwind(uint64_t);
extern "C" const char lsasm_probe_unwind_ret[], lsasm_probe_harness_ret[];
struct Walk { int n; uint64_t ip[3], kept[3][6]; };
static _Unwind_Reason_Code walk_frame(_Unwind_Context* ctx, void* arg) {
    Walk* w = static_cast<Walk*>(arg);
    const int dwarf[6] = {3, 6, 12, 13, 14, 15};   // (rbx, rbp, r12-r15)
    w->ip[w->n] = _Unwind_GetIP(ctx);
    for (int i = 0; i < 6; i++) w->kept[w->n][i] = _Unwind_GetGR(ctx, dwarf[i]);
    return ++w->n < 3 ? _URC_NO_REASON : _URC_END_OF_STACK;
}
extern "C" __attribute__((noinline)) uint64_t lsasm_unwind_check() {
    Walk w = {};
    _Unwind_Backtrace(walk_frame, &w);   // (frames: this function, the probe, the harness)
    uint64_t bad = w.n == 3 ? 0 : 1;
    if (w.ip[1] != (uint64_t)(uintptr_t)lsasm_probe_unwind_ret) bad |= 2;
    if (w.ip[2] != (uint64_t)(uintptr_t)lsasm_probe_harness_ret) bad |= 4;
    for (int i = 0; i < 6; i++)   // (as the harness set them: rbx 0x1001, rbp 0x1002, r12-r15 0x1003-0x1006)
        if (w.kept[2][i] != 0x1001u + i) bad |= 8u << i;
    return bad;
}
#endif
#ifdef _WIN32
static int unwound;
static LONG CALLBACK on_fault(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = e->ContextRecord;
    DWORD64 base = 0;
    PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c->Rip, &base, nullptr);
    if (!f) {
        std::fprintf(stderr, "FAIL: no unwind data at the fault\n");
        std::_Exit(3);
    }
    void* data = nullptr;
    DWORD64 frame = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c->Rip, f, c, &data, &frame, nullptr);
    c->Rax = 0xFA17;   // (as if the kernel returned it: the caller goes on from its return address)
    unwound++;
    return EXCEPTION_CONTINUE_EXECUTION;
}
// (the single steps: every one inside [step_begin, step_end) unwound one frame, on a copy of its context, must give back
// the whole nonvolatile state: rbx, rbp, r12-r15, and in Win64 rsi, rdi and xmm6-xmm15 too, which System V lets the
// body clobber)
struct Kept { uint64_t gpr[8]; M128A xmm[10]; };
static Kept kept_of(const CONTEXT* c) {
    Kept k = {};
    const uint64_t g[6] = {c->Rbx, c->Rbp, c->R12, c->R13, c->R14, c->R15};
    std::memcpy(k.gpr, g, sizeof g);
#ifdef LSASM_WIN64
    const M128A x[10] = {c->Xmm6, c->Xmm7, c->Xmm8, c->Xmm9, c->Xmm10, c->Xmm11, c->Xmm12, c->Xmm13, c->Xmm14, c->Xmm15};
    k.gpr[6] = c->Rsi, k.gpr[7] = c->Rdi;
    std::memcpy(k.xmm, x, sizeof x);
#endif
    return k;
}
static Kept step_kept;
static uint64_t step_begin, step_end, step_ret, step_rsp, step_bad_at;
static int step_on, step_inside, step_count, step_bad, step_total;
static LONG CALLBACK on_step(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !step_on) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = e->ContextRecord;
    if (!step_inside && c->Rip == step_begin) {
        step_inside = 1;
        step_ret = *(const uint64_t*)c->Rsp;
        step_rsp = c->Rsp + 8;
        step_kept = kept_of(c);
    }
    if (step_inside && c->Rip >= step_begin && c->Rip < step_end) {
        CONTEXT u = *c;
        DWORD64 base = 0;
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(u.Rip, &base, nullptr);
        bool ok = f != nullptr;
        if (ok) {
            void* data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, u.Rip, f, &u, &data, &frame, nullptr);
            const Kept k = kept_of(&u);
            ok = u.Rip == step_ret && u.Rsp == step_rsp && !std::memcmp(&k, &step_kept, sizeof k);
        }
        step_count++;
        if (!ok && !step_bad++) step_bad_at = c->Rip - step_begin;
    }
    if ((step_inside && c->Rip == step_ret) || ++step_total > 100000) {
        step_on = 0;
        c->EFlags &= ~0x100u;
    } else {
        c->EFlags |= 0x100u;
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}
template <class Call> static void step_through(uint64_t fn, const char* name, Call call) {
    DWORD64 base = 0;
    PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(fn, &base, nullptr);
    CHECK(f != nullptr);
    step_begin = base + f->BeginAddress, step_end = base + f->EndAddress;
    step_inside = step_count = step_bad = step_total = 0;
    step_on = 1;
    __asm__ volatile("pushfq\n\torq $0x100, (%%rsp)\n\tpopfq" ::: "memory", "cc");
    call();
    step_on = 0;
    if (step_bad)
        std::fprintf(stderr, "%s: %d of %d steps unwound wrong, the first at +%#llx\n", name, step_bad, step_count,
                     (unsigned long long)step_bad_at);
    CHECK(step_inside && step_count > 5 && step_bad == 0);   // (align0 in System V is the shortest probe)
}
#ifdef __clang__
// (a fault in a kernel taken by a caller's __except, as guarded_copy (gpu/vk/vk_memory.cpp) takes one in what it calls:
// built as the game builds it, -fms-extensions, and dispatched by Windows itself through the kernel's SEH data)
static __attribute__((noinline)) int guarded(uint64_t p, uint64_t* out) {
    __try {
        *out = lsasm_probe_fault(p);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return 0;
    }
    return 1;
}
#endif
#endif
int main() {
    volatile uint64_t a = 0x100000001ull, b = 0x20000, c = 0x300, d = 0x40, e = 0x5000000, f = 0x6000000000ull;
    CHECK(lsasm_probe_args(a, b, c, d, e, f) == a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f);
    uint64_t r = 0, sum = 0;
    for (uint64_t i = 0; i < 1000; i++) {   // (values live across the calls, in callee-saved registers at -O2)
        sum += lsasm_probe_clobber(i) * (i | 1);
        CHECK(lsasm_probe_args(i, i + 1, i + 2, i + 3, i + 4, i + 5) == 21 * i + 70);
    }
    uint64_t want = 0;
    for (uint64_t i = 0; i < 1000; i++) want += (i + 1) * (i | 1);
    CHECK(sum == want);
    const uint64_t changed = lsasm_probe_harness(lsasm_probe_clobber, 41, &r);
    if (changed) std::fprintf(stderr, "callee-saved registers changed: %#llx\n", (unsigned long long)changed);
    CHECK(changed == 0 && r == 42);
    const Fn aligned[] = {lsasm_probe_align0, lsasm_probe_align1, lsasm_probe_align2};
    for (int i = 0; i < 3; i++) {   // (the body's rsp 16-byte aligned, with an even and an odd count of pushes)
        r = 99;
        const uint64_t kept = lsasm_probe_harness(aligned[i], 0, &r);
        if (r) std::fprintf(stderr, "lsasm_probe_align%d: rsp %% 16 == %llu in the body\n", i, (unsigned long long)r);
        CHECK(kept == 0 && r == 0);
    }
    const Fn table = lsasm_probe_table;   // (LSASM_RODATA's data, reached RIP-relative)
    CHECK(lsasm_probe_table(2) == 0x3333 && lsasm_probe_table(5) == 0x2222);
    CHECK(lsasm_probe_harness(table, 7, &r) == 0 && r == 0x4444);
#ifdef LSASM_WIN64
    // (a one-argument call owes its callee the 32-byte home area alone: on a stack that ends there, the page above it
    // unreadable, a kernel of one argument must not read the fifth or sixth one's slot. Before any handler: a read is a crash)
    char* stack = static_cast<char*>(VirtualAlloc(nullptr, 2 * 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    DWORD was = 0;
    CHECK(stack && VirtualProtect(stack + 4096, 4096, PAGE_NOACCESS, &was));
    std::fprintf(stderr, "(a one-argument call with the home area alone: a crash here is a read of a slot it did not pass)\n");
    CHECK(lsasm_probe_on_stack(lsasm_probe_clobber, 41, stack + 4096) == 42);
    CHECK(lsasm_probe_on_stack(lsasm_probe_table, 2, stack + 4096) == 0x3333);
#endif
#ifndef _WIN32
    r = 0;
    const uint64_t walked = lsasm_probe_harness(lsasm_probe_unwind, 0, &r);
    if (r) std::fprintf(stderr, "the unwind from lsasm_probe_unwind's body: %#llx wrong (bits: frames, the probe's return, "
                        "the harness's, rbx, rbp, r12-r15)\n", (unsigned long long)r);
    CHECK(walked == 0 && r == 0);
#endif
#ifdef _WIN32
#ifdef __clang__
    volatile uint64_t kept_cell = 9;
    r = 0;
    CHECK(guarded((uint64_t)(uintptr_t)&kept_cell, &r) == 1 && r == 9);
    CHECK(guarded(8, &r) == 0);   // (address 8: a fault, which the __except takes)
#else
    std::printf("note: the __except trip needs clang's __try (the game's compiler): not built with this one\n");
#endif
    AddVectoredExceptionHandler(1, on_fault);
    r = 0;
    const uint64_t after_fault = lsasm_probe_harness(lsasm_probe_fault, 8, &r);
    if (after_fault) std::fprintf(stderr, "callee-saved registers changed by the unwind: %#llx\n", (unsigned long long)after_fault);
    CHECK(unwound == 1 && after_fault == 0 && r == 0xFA17);
    AddVectoredExceptionHandler(1, on_step);
    volatile uint64_t cell = 7;
    step_through((uint64_t)(uintptr_t)lsasm_probe_args, "lsasm_probe_args", [&] { r = lsasm_probe_args(a, b, c, d, e, f); });
    CHECK(r == a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f);
    step_through((uint64_t)(uintptr_t)lsasm_probe_clobber, "lsasm_probe_clobber", [&] { r = lsasm_probe_clobber(41); });
    CHECK(r == 42);
    step_through((uint64_t)(uintptr_t)lsasm_probe_fault, "lsasm_probe_fault",
                 [&] { r = lsasm_probe_fault((uint64_t)(uintptr_t)&cell); });
    CHECK(r == 7);
    step_through((uint64_t)(uintptr_t)lsasm_probe_align0, "lsasm_probe_align0", [&] { r = lsasm_probe_align0(0); });
    step_through((uint64_t)(uintptr_t)lsasm_probe_align1, "lsasm_probe_align1", [&] { r = lsasm_probe_align1(0); });
    step_through((uint64_t)(uintptr_t)lsasm_probe_align2, "lsasm_probe_align2", [&] { r = lsasm_probe_align2(0); });
    CHECK(r == 0);
#ifdef LSASM_WIN64   // (System V's is four instructions, no frame: nothing to unwind)
    step_through((uint64_t)(uintptr_t)lsasm_probe_table, "lsasm_probe_table", [&] { r = lsasm_probe_table(3); });
    CHECK(r == 0x4444);
#endif
#endif
    return 0;
}
'''

# (a kernel whose frame is more than a page could skip Windows' guard page below the stack with its first store: the
# macros probe nothing, so lsasm.h stops the assembly of one instead)
FRAME = """#include "gpu/asm/lsasm.h"
LSASM_FUNC lsasm_frame
    LSASM_ARGS 1
    LSASM_PUSH rbx
    LSASM_ALLOC %d
    LSASM_END_PROLOGUE
    mov qword ptr [rsp], 0
    LSASM_FREE %d
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_frame
"""


def frame_bound(cxx, work):
    """In each convention, a frame of 3 KB scratch assembles and one of 4 KB (a page and the push) does not"""
    for conv, defines in asm_kit.conventions():
        for scratch, fits in ((3072, True), (4096, False)):
            src = Path(work) / ("frame_%s_%d.S" % (conv, scratch))
            src.write_text(FRAME % (scratch, scratch), encoding="utf-8")
            r = subprocess.run([cxx, *defines, "-I" + str(asm_kit.ROOT), "-x", "assembler-with-cpp", "-c", str(src),
                                "-o", str(src.with_suffix(".o"))], capture_output=True, text=True)
            if (r.returncode == 0) != fits or (not fits and "4096" not in r.stderr):
                raise SystemExit("FAIL frame bound (%s): LSASM_ALLOC %d %s\n%s" % (
                    conv, scratch, "did not assemble" if fits else "assembled, or not stopped by the bound", r.stderr))
        print("PASS frame bound (%s): LSASM_ALLOC 3072 assembles, 4096 stops at the page" % conv)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX") or "g++", help="the C++ compiler (default: CXX, else g++)")
    parser.add_argument("--clang", help="the clang of the cross assembly (default: beside --cxx, else on PATH)")
    args = parser.parse_args()
    if not asm_kit.x86_64():
        print("SKIP: not an x86-64 host")
        return
    with tempfile.TemporaryDirectory(prefix="asm-abi-") as tmp:
        asm_kit.run_fixture(args.cxx, "asm_abi", FIXTURE, [asm_kit.ROOT / "tests/asm_abi_probe.S"], tmp,
                            extra=["-fms-extensions"] if asm_kit.WINDOWS else [], clang=args.clang)   # (__try: the game's flag)
        frame_bound(args.cxx, tmp)


if __name__ == "__main__":
    main()
