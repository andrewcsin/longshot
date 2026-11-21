# Guest-register stores in lifted loops

A lifted loop keeps its guest registers in host registers only if LLVM can move the loop's stores of them out of the
loop, to its exits (LICM's scalar promotion). This page says why the stores stay in the loop, what the build's
compile-only switches for it change, and what is left. Each switch is off by default: the build is then main's.

| Switch (compile only: not in the lift key) | What it does |
|---|---|
| `RX_LOOP_SINK=1` | The interrupt poll's call is `willreturn`: a polled loop may keep its guest registers out of memory until it exits; the page marks stay release stores ([below](#rx_loop_sink-the-poll-told-it-returns)) |

## Why the stores stay

The evidence comes from the optimized IR (clang 22, `-O1` to `-O3`, the build's flags): the context stores of each loop
(a strongly connected component of the CFG) of lifted functions were counted, with what else the loop holds. Those
per-function counts were taken locally and are not published. A minimal lifted-shaped loop isolates each cause: a guest
load, a guest store and its mark, three registers stepped, and the back-edge poll (`tests/test_loop_sink.py` compiles
it, and a loop that only loads guest memory).

1. **The page mark's ordered atomic store.** `A64_MARK` is two `__atomic_store_n(..., __ATOMIC_RELEASE)` stores.
   On the branch this comes from (clang 22) the loops that held them kept their stores, relaxed marks the same. In
   `tests/test_loop_sink.py` (clang 23.1.5, `-O1` and `-O2`) they do not: once the poll is `willreturn`, the copy loop
   keeps no context store with its release marks in it.
2. **The interrupt poll's call.** `A64_POLL` calls `a64_poll_cur()` when the flag is set. C cannot say that a call
   returns (LLVM's `willreturn`), so LLVM counts the loop as one that may throw. A store can then be sunk only if the
   memory is not visible after an unwind, and the context, a `noalias` argument, is visible. `nx2/poll.py` already puts
   the poll after the body's stores for this reason. The minimal loop with the call kept 3 stores an iteration;
   without the call it kept none.
3. **`A64_OPAQUE`'s empty inline asm** (a64-kit's whole-vector writes, `a64_vset64` and the like). An inline asm call
   has no `willreturn` either, so it acts as cause 2 in every loop that writes a vector register.
4. **FPX helper calls** (`a64_fpx_*`, handed `c`). The helper may read or write any field, so every dirty register is
   stored before the call and loaded after it.
5. **Guest calls in the loop** (BL, BLR, site-cached calls). The callee reads the context.
6. **Stores on some paths only** (a switch VM's cases, the exits of an inner loop). LICM inserts a store at the exit
   only if one of the loop's stores to that field always executes, or if the argument is `writable`, which C cannot
   say. `A64_LOCAL_REGS` (C locals, `nx2/guest_locals.py`) is the tool for these.

**Aliasing is not a cause.** Guest memory and the context are already told apart: the context is `restrict` and
`noescape` (`A64_NOESC`), and guest pointers are integers made into pointers. Loads of guest registers are forwarded
across guest stores in the same loops. Type-based alias analysis would add nothing, so `-fno-strict-aliasing` stays.

On the branch, at `-O2`, fixing cause 1 alone or cause 2 alone changed nothing: each one kept the stores in the loop by
itself. The fixture's loops on main's compiler need only cause 2 fixed (below).

## RX_LOOP_SINK: the poll told it returns

`nx2/build.py` `loop_sink_flags`, `native_flags`. With `RX_LOOP_SINK=1` the lifted code and the shared A64 helpers are
built with `-mllvm -force-attribute=a64_poll_cur:willreturn`: cause 2 is gone. This is true: the call hands the core on
and returns when the thread runs again.

- A polled loop can then keep its guest registers in host registers until it exits. In `tests/test_loop_sink.py`
  (clang 23.1.5, `-O1` and `-O2`, the bitmap off and on) both loops, a copy loop with a guest store and its marks and a
  loop that only loads, keep no context store with the switch on, and store their registers every iteration with it
  off.
- The marks are still main's release stores, each after the guest store it marks (the test checks both in the IR).
  The context is the thread's own (`restrict`, `noescape`), never read by the collector, so its stores may move past
  them.
- Polls still happen at every back edge, each one a relaxed load of `c->poll`, and are taken as often as before (the
  test counts them, with requests the loop itself raises).
- At a poll, the context in memory may now be older than the loop's registers. `hos_vcore_checkpoint` is already
  required never to read it (`host/hos_thread.c`); loop loads were already kept in host registers across polls.
- The emulator-hosted DLL is left alone: its loops poll through `a64_poll(c)` (`A64_POLL_CTX`), which takes the context.
- The build's log says `build: RX_LOOP_SINK=1: ...` when it is on, so an A/B run can tell which executable it took, and a
  development pack (`dev.py pack`) with it on builds the game even when no file changed.
- A base is built without it, from `dev.py packs base` (a base you name) as from `dev.py base` (the shared one, which runs
  it): a base is every A/B's off side, and the shared one is keyed by its commit alone, whichever order the builds come in.

Unset, empty, `0`, `off`, `false` or `no`: the flags main has; `a64.h` is the same either way. The switch is compile-only
(not in the lift key): a build that changes it compiles the lifted code again, and translates the game again only where
the translated C is gone. A development checkout's `work` folder keeps it, and so does `LONGSHOT_KEEP_BUILD_FILES=1`; a
player's build folder lets it go after the build, so changing the switch there translates the game again. For an A/B,
build with `LONGSHOT_KEEP_BUILD_FILES=1` (or in a development checkout) with the switch unset, copy the game folder, then
build with it on.

### Not kept: plain marks

The switch first also made the page marks plain byte stores on x86-64 (`A64_MARK_PLAIN`), which lets LICM sink a storing
loop's context stores, as the branch saw it. Review asked for it to go, and it went: the renderer's collector takes a mark with an acquire
exchange while game threads store them, and a plain store racing with it is a data race in C11, so the compiler may
merge or drop a mark that the collector cleared in between. x86-64's store order does not help with what the compiler
emits.

### Measured on the branch it came from

A synthetic lift probe (a scratch harness, not in the repository, on a local performance branch with lift changes main
does not have, another PC) measured the switch when it had both halves, plain marks and the poll's `willreturn`: about
5% fewer dynamic lifted instructions and 6 to 8% less time a frame at `-O1` to `-O3`. Those numbers belong to the form
with plain marks, which is not kept. The same probe measured each half alone at `-O2`: the poll's `willreturn` alone,
what the switch now does, changed its dynamic instruction count by 0.0% there, where the fixture's loops on main's
compiler lose their context stores with it. The switch as it is has not been measured on that probe again, nor in
play.

### Tried, not kept

- **`A64_OPAQUE` as `__arithmetic_fence`** (an intrinsic, `willreturn`, which also keeps the 16-byte store whole).
  Counted locally on lifted functions (the counts are not published): a few stores and instructions fewer, but many more
  spills. It would also be a lift-time change to a64-kit's header. Not done.
- **Relaxed marks** (`__ATOMIC_RELAXED`): no change. LICM treats them as it treats release stores.

## What is left

Most of the remaining in-loop stores are causes 4 to 6. The biggest is the FPX helpers' interface: a helper handed
`c` pins every dirty register around it. A helper that takes `fpcr` by value and returns its result and the new FPSR
bits in registers, building the context its exact fallback needs on its own stack, would let those loops keep their
registers. Not done.
