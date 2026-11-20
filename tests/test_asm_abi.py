"""The hand-written kernels' calling-convention and unwind macros (gpu/asm/lsasm.h) keep both conventions.

Probes (tests/asm_abi_probe.S) written with the macros take six arguments, push callee-saved registers, save xmm6-xmm15
and clobber everything; a harness calls them with every callee-saved register set to its own value. Checked, in the host's
convention and (Windows) in the System V one through sysv_abi: all six arguments arrive, every callee-saved register comes
back, and on Windows a fault inside a kernel unwinds through its SEH data to the caller with the registers restored (what
guarded_copy's __try needs, gpu/vk/vk_memory.cpp). On Windows each probe is also run one instruction at a time (the trap
flag) and every step unwound by Windows' own unwinder, as a sampler stopping the thread there does (host/mkw_glue.c): it
must give the caller, its stack pointer and the callee-saved registers, in the epilogue too, which Windows takes only as
one add to rsp, pops and the ret (a vzeroupper before the ret, or xmm restores after a first add, failed this). clang's
assembler takes the macros for ELF and COFF.

python -I -B tests/test_asm_abi.py --cxx <compiler>
"""
import argparse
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
extern "C" LSASM_ABI uint64_t lsasm_probe_harness(Fn fn, uint64_t arg, uint64_t* result);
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
// (the single steps: every one inside [step_begin, step_end) unwound one frame, on a copy of its context)
static uint64_t step_begin, step_end, step_ret, step_rsp, step_regs[6], step_bad_at;
static int step_on, step_inside, step_count, step_bad, step_total;
static LONG CALLBACK on_step(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !step_on) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = e->ContextRecord;
    if (!step_inside && c->Rip == step_begin) {
        step_inside = 1;
        step_ret = *(const uint64_t*)c->Rsp;
        step_rsp = c->Rsp + 8;
        const uint64_t r[6] = {c->Rbx, c->Rbp, c->R12, c->R13, c->R14, c->R15};
        std::memcpy(step_regs, r, sizeof r);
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
            const uint64_t r[6] = {u.Rbx, u.Rbp, u.R12, u.R13, u.R14, u.R15};
            ok = u.Rip == step_ret && u.Rsp == step_rsp && !std::memcmp(r, step_regs, sizeof r);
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
    CHECK(step_inside && step_count > 10 && step_bad == 0);
}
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
#ifdef _WIN32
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
#endif
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    if not asm_kit.x86_64():
        print("SKIP: not an x86-64 host")
        return
    with tempfile.TemporaryDirectory(prefix="asm-abi-") as tmp:
        asm_kit.run_fixture(args.cxx, "asm_abi", FIXTURE, [asm_kit.ROOT / "tests/asm_abi_probe.S"], tmp)


if __name__ == "__main__":
    main()
