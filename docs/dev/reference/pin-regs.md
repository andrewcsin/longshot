# Guest registers in host registers across calls (A64_PIN_REGS)

An experiment measured as a no-go, kept apart from the game's build: [nx2/pin_regs.py](../../../nx2/pin_regs.py), a
pass over lifted C driven by `A64_PIN_REGS=<registers>`. This page is what it does, what it measured, and what a full
integration would still need. Nothing of the game's build runs it: the lift ([nx2/lift.py](../../../nx2/lift.py)) does not
import it and [nx2/rtgen.py](../../../nx2/rtgen.py) writes the game's runtime without it, so the game's lift key, its
generated `a64.h` and its object keys are what they are without this page's code. Only
[nx2/pin_regs_fixture.py](../../../nx2/pin_regs_fixture.py) runs the pass, over programs the real lifter emits from a
made-up image, and builds them against the pinned runtime `pin_regs.write_rt` writes. The game could not be built with
it anyway (the pass stops at the game's setjmp callers and at the gameplay HUD wrapper, and the host's callers of lifted
functions do not compile against the pinned signature: [below](#what-a-full-integration-still-needs)).

The fixture is not one of `tests/run_all.py`'s checks (it runs `tests/test_*.py` and `nx2/test_*.py`): it needs Clang 19 or later for
`preserve_none`, and the standard suite's Linux jobs install Ubuntu 24.04's Clang 18. Run it by hand:

```sh
python -I -B nx2/pin_regs_fixture.py                    # Windows: the Builder's llvm-mingw, through LONGSHOT_MINGW
python3 -I -B nx2/pin_regs_fixture.py --cc clang-19     # Ubuntu 24.04: apt install clang-19
```

## What it does

Lifted code keeps the guest's registers in `GuestContext`, and every lifted function is `void f(Ctx *)`: clang keeps a
guest register in a host register inside one function, but stores it to the context before every call and exit and
reads it again after. With `A64_PIN_REGS`, every lifted function becomes

```c
A64_PFN A64Ret f_80001234(Ctx *__restrict A64_NOESC c, A64_PIN_PARAMS)   /* A64_PFN: __attribute__((preserve_none)) */
```

clang's `preserve_none` convention. On x86-64 it passes 12 arguments in registers (R12, R13, R14, R15, RDI, RSI,
RDX, RCX, R8, R9, R11, RAX; [clang's documentation](https://releases.llvm.org/22.1.0/tools/clang/docs/AttributeReference.html#preserve-none)),
preserves only RSP and RBP, and leaves the XMM registers to the C convention. The context takes one; the pinned guest
registers (at most 10: with 11 an indirect `musttail`, a site-cached BR, has no register left for its target and clang
22 stops with "ran out of registers") are the function's parameters `xN_`, and every direct call, tail call (`musttail`
needs the one signature everywhere) and site-cached BLR / BR hands them on. A call returns one or two in host
registers (`A64Ret`: RAX:RDX on System V; Win64 returns 16 bytes through memory, so there one comes back in RAX and a
second through the context).

Two contracts for what comes back, in the `a64_pin.h` the pass writes beside the pinned C:

- **exact** (the default): every pinned register. x0, then SP, then x1 come back in host registers; every other pinned
  register is stored to the context by the callee at each return and read again by the caller. It assumes nothing
  about the guest's code.
- **`A64_PIN_ABI=1`**: AAPCS64, as `A64_LOCAL_REGS` already trusts it, one step further: x0 and x1 (the result
  registers) come back, and the caller keeps its own copy of every other pinned register. Callee-saved ones come back
  unchanged by the ABI; the others are undefined after a call, and a conforming caller never reads them. The context
  can still hold a value the callee stored there (a lowered SP at an SVC in its frame), so `a64_run` keeps the
  registers a call does not hand back and puts them back after it: a site's miss and its second slot (the runtime's
  `a64_run`) read the caller's own values again, as a cached hit does.

The context is written back only where something outside the lifted functions reads it: an SVC (stored before, read
again after), a trap (`a64_trap`, `recomp_unhandled`), an indirect call or jump that misses its site's cache (stored,
`a64_icall_site` / `a64_ijump_site`, read again), and an HLE hook (`a64_hooks.c`: an exit trampoline that stores, calls
the host function and reads again). Interrupt polls hand the backend nothing ([nx2/poll.py](../../../nx2/poll.py)), so they
need nothing. The host's `void f(Ctx *)` world enters lifted code through `a64_run(c, f)` (`pin_regs.write_rt`'s
`a64.h`): the pinned registers from the context, the returned ones back.

It is a pass over finished C (`pin_regs.pin_dir`), meant for after the lift's last edit (`chunks.edit_c`), so every
game patch would still find its anchors in the plain text, and the lifter's emission is untouched: off, the C is byte
for byte what it was. It checks everything before it writes: a refusal leaves the folder as the lift wrote it. A function that hands the context to something other than the kit's own helpers (a host
call a patch put in, spliced code) or uses the register file other than as `c->x[N]` keeps a context-based body: its head
stores the parameters, each transfer reads them first and each call stores what came back.

### How it relates to A64_LOCAL_REGS

Main's locals ([nx2/guest_locals.py](../../../nx2/guest_locals.py): `A64_LOCAL_REGS`, 6 by default, and `A64_LOCAL_FLAGS`)
make a function's most used registers and its flags C locals, written back at the kit's synchronization marks: still
through the context at every call and return, but only what changed and only what the callee can read. Pinning is the
other half: it takes the context out of the call boundary itself, for every function (one signature), with no locals of
its own beyond the parameters. The pass stops on C lifted with main's locals on (one owner of the registers): it needs
`A64_LOCAL_REGS=0` and `A64_LOCAL_FLAGS=0`. Both rest on the same AAPCS64 reading when `A64_PIN_ABI=1` is set.

## Measured

These are the measurements of the branch this comes from (exp/x86-asm-sync, 342422dd), not repeated on main; that branch
had no locals by default then, and `A64_LOCAL_REGS` below is its earlier hot-list form. 2026-11-17, Windows, clang
22.1.8 (`--target=x86_64-w64-windows-gnu -march=native`, the build's lifted-code flags), another PC (RX 9070 XT), no
game run. The workload is synthetic: an entity loop through vtables, leaf calls, FMLA math, a switch VM, a sort, a
broadphase; 40 functions. Each variant is named with its contract: exact unless it says ABI (`A64_PIN_ABI=1`). Every
build's results were checked against Unicorn and against the plain build on four (frames, seed) runs.

The timings come from two scratch harnesses that are not in the repository (`work/lift-probe`, `work/regpin`), so they
cannot be repeated from the tree. What the tree reproduces is the equivalence, not the timing:
[nx2/pin_regs_fixture.py](../../../nx2/pin_regs_fixture.py) builds made-up programs plain and pinned, for each contract
(exact on any callees, ABI on callees that keep AAPCS64), at -O1 and -O2, and compares what they leave behind.

The workload through `work/lift-probe/probe.py --ab --rounds 5` (best ms a frame; dynamic counts single-stepped; the
baseline's ms moved 0.097-0.101, 0.085-0.090 and 0.081-0.085 between runs):

| variant | cold -O1 ms | cold -O3 ms | hot -O2 ms | dyn lifted ins, -O3 | static ins, -O3 |
|---|---|---|---|---|---|
| `A64_PIN_REGS=0` | +0.7% | -2.7% | -3.4% | -2.3% | -3.0% |
| `0,31` | +1.3% | -2.2% | +1.1% | -2.3% | -2.4% |
| `0,1,30,31` ABI | -2.0% | -2.3% | +1.5% | -2.3% | -1.1% |
| `0-7,30,31` ABI | +0.8% | -0.4% | -0.6% | -1.5% | +1.4% |
| `0-7,30,31` exact | +5.5% | +12.3% | +12.9% | +13.4% | +21.7% |
| `A64_LOCAL_REGS=4` (for comparison) | -1.0% | +0.4% | +0.8% | = | = |
| `A64_LOCAL_REGS=6` | -2.9% | +0.5% | +1.9% | = | = |

(The probe's dynamic context count rises in the pinned builds, -O3 119,778 -> 158,265-186,624 ld+st a frame, while
the instructions fall; its analysis was adapted to the pinned convention and this is not explained here. The
`A64_LOCAL_REGS` rows change only the hot build: -O2 hot 135,503 ld+st, +2.4% instructions.)

The same workload in a harness of its own (`work/regpin`, scratch, 25 interleaved rounds of 3 x 400 frames, medians): -O1 `0`
-3.8%, `0,1,30,31` ABI -2.3%, `0-7,30,31` ABI -2.5%; -O2 the exact variants +7.6% to +10.5%, `0,1,30,31` ABI -4.6%,
`0-7,30,31` ABI -2.4%, `A64_LOCAL_REGS=6` -9.4%. Dynamic host instructions there, -O2: `0` and `0,31` -0.7%, ABI
four -0.8%, exact ten +7.1%, and `A64_PIN_REGS=18` (a register the workload never uses: only the convention changes)
-8.3%. So on this workload most of what -O2 gains is `preserve_none` itself (no callee-saved pushes and pops), and
pinning live guest registers gives part of it back: every one a function keeps live across a call is spilled
(`preserve_none` preserves nothing), and Win64 returns the second register through memory.

**No-go.** The best case on the synthetic workload is about -2% to -4% of lifted-code time, inside the run-to-run
spread of the hot build, and exact ten-register pinning is slower (+12.9% hot at -O2). Static counts of instructions,
spills and context accesses over the game's own lifted functions pointed the same way: every variant grew. The
per-function counts were taken locally and are not published; the made-up programs of nx2/pin_regs_fixture.py are
authored code on which such a comparison can be made again. `A64_LOCAL_REGS` (in the tree) and the store-mark work give
more for less.

## What a full integration still needs

Each item is a place where the host or the runtime sees the registers, or where a tool reads the lifted C's shape. The
line numbers are the branch's, at the time of the measurement.

- **The build itself.** Putting the pass and the pinned runtime in the game's build, even off, changes the lift's
  sources and the generated `a64.h`: every installation would translate and compile the game again on its next
  update, for no change. That is why they are kept apart here; a playable variant would pay it once, for a measured gain.

- **The host's callers of lifted functions.** Every `A64Fn f = a64_lookup(...); f(c)` must become `a64_run(c, f)`
  (a compile error until then: the pinned `A64Fn` takes more arguments): host/hos_main.c (lines 238, 580, 609, 743, 843,
  859, 922-923, 1008, 1328), host/hos_thread.c:533 (the thread entry), host/oot_menu.c (79, 92, 147),
  host/oot_heap_retry.c (`gpu_alloc_in`, `hos_oot_gpu_alloc`: an `A64Fn game` called directly), and direct calls
  such as host/oot_voice.c's. The Linux Tracy wrappers assume the plain signature too. The generated
  `a64_stubs.c` and `nvn2_exports.c` functions are hook targets, plain
  `void f(Ctx *)` behind the hooks' trampolines, and need nothing; `a64_icall` from the host stays as it is.
- **`A64_PIN_ABI`'s host boundary.** `a64_run` hands back only x0 and x1 there: a host caller that reads any other
  pinned register from the context after a guest function returns (an out-of-ABI helper, a thread's exit state) reads
  its value from before the call. Each such caller needs auditing, or the exact contract. nx2/pin_regs_fixture.py
  compares only what AAPCS64 defines after the run for these builds.
- **Host functions in the call-site caches** (`a64_lookup_host`, host/hos_hostcall.c): they are `void f(Ctx *)`, not the
  pinned signature, so with `A64_PIN` a64_lookup no longer answers them and every NVN proc call goes the slow way
  (site miss, `a64_call_miss`), where two threads can meet its one-time initialisation (host/hos_hostcall.c's
  `static int stats`). They need pinned thunks: a fixed table of generated `A64_PFN` trampolines, one per host call
  slot, each storing, calling its slot and reading again.
- **setjmp.** A call of a setjmp owner is wrapped in `recomp_sj_setjmp` (host/hos_setjmp.c); a longjmp comes back with
  the host registers of the setjmp, so the pinned values in that frame are the ones before the call. The pass stops on
  one. The wrapper must store the pinned registers before the setjmp and, on the second return, run the target with
  `a64_icall` and read every pinned register from the context (the longjmp's BR stores them first: it is an indirect
  jump). The game has such calls.
- **Traps and halts** see the registers (stored first); a thread the OS layer resumes after a trap needs nothing more.
- **Thread switches** are SVCs or polls: an SVC stores and reads again, a poll hands nothing and the fiber keeps its
  host registers. A host that reads another thread's context while it runs (a debugger, a crash dump) sees registers
  as of that thread's last SVC, trap, miss or hook.
- **C++ exceptions** in guest code unwind by loading every register from the unwinder's saved frame and branching:
  through the context (an indirect jump stores, the landing pad is reached as an entry and reads its parameters). No
  change, but untested here.
- **The game's own patches** (nx2/oot_patches.py and the `Lifter.after` sites) run before the pass and anchor on the
  plain text; the functions they put host calls into become context based. A patch that is applied later (after
  `pin_dir`) would have to be written against the pinned text. The gameplay HUD wrapper
  (`patch_gameplay_hud_screen`) defines a plain helper with the function's body after the lifted function: the pass,
  which cuts the C from one lifted head to the next, would pin it as part of the wrapper, and the helper cannot be the
  pinned `A64Fn` host/hos_wide_ui.c calls. The pass stops on a definition between lifted functions; pinning it needs
  the wrapper and the helper as separate functions with their own signatures and returns.
- **Tools that read the lifted C**: nx2/lifted_c.py (split_hot, build.py's memory estimate, chunks) would have to find
  the pinned head (`A64_PFN A64Ret f_X(Ctx *__restrict A64_NOESC c, A64_PIN_PARAMS) {`) too.
  nx2/split_giants.py has its own head pattern and leaves pinned functions whole (giant functions then compile as one:
  longer builds). split_hot groups functions by `f_X(c)` calls, which are `A64_PCALL(f_X)` now: its grouping gets worse.
  chunks.seed_from_gen reads plain heads only (a boundary seed from a pinned gen falls back to rechunking).
- **A64_LOCAL_REGS and A64_LOCAL_FLAGS** together with pinning: the pass stops. A combination would run localize_regs
  with the pinned registers taken out of its choice and marks; a lift with pinning on would turn main's default locals
  off first.
- **PGO.** The signature and every call site change, so a profile from a plain build does not fit a pinned one
  (`RX_PGO`'s profile must be counted again on a pinned build); the lift key already differs.
- **Linux.** The System V return (RAX:RDX) is the better case and is not measured here (no Linux PC): the second
  returned register costs a store and a load per call on Windows only.
- **Toolchain.** Checked with the installed clang 22.1.8 for x86_64-w64-windows-gnu and x86_64-linux-gnu (tools.lock
  pins llvm-mingw 20261104, not installed on the measuring PC). clang documents `preserve_none` as "still unstable":
  every lifted object, the runtime and the host callers must come from one compiler (the object store keys on the
  compiler already). msys2's GCC 14 ignores the attribute with a warning, so a pinned lift is clang only, as the
  lifted code's build is; a pinned build would first probe its compiler and target as nx2/pin_regs_fixture.py does
  (`preserve_none` with warnings as errors, an indirect `musttail` with the context and ten registers).
- **The emulator-hosted DLL build** (nx2/rt/eden_shim.c) hands `a64_lookup`'s functions to its host as `MkwFn`
  (`mkw_recomp_lookup`): that host would have to call them the pinned way too, and its `A64_POLL_CTX` callback would
  have to store and read the pinned registers.
