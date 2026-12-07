# fx

With `HOS_NATIVE_FX` on (the default), one trigger routine runs on a host kernel: it splits an effect's matrix into
unit axes and lengths. The lift handles declined calls. The
[native FX reference](../../../docs/dev/reference/native-fx/README.md) covers the kernels and their proofs.

**In the game** (2026-12-06): `HOS_NATIVE_FX=check`, with every native area of the run merged and at check, in the
child Market and child Kakariko, a few minutes each: 0 mismatches. CPU at a 60 fps cap, `main` against the change with
the process's CPU split by A/B side (A/A noise about ±1 %): -0.52 %. (Both triggers were wired then.)

**Angle fraction — slower (65.04 against 49.49 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift,
offline bench), left unwired.** Since `LONGSHOT_FP_NATIVE` (#2235) main's lifted float code is faster, and the
baseline tool (main's own object of the routine against the kernel, 2,000 kit cases, 51 interleaved rounds on one
core) finds the kernel slower before the hook's own cost and the float-control guard are counted. Its callback and site
row are removed: every call of the routine (a sound's angle against a listener axis as a fraction between two limits)
runs lifted. The kernel, its hook and their tests stay.

**Reverb — declines every call in play (delay-line length or place), off.** In check mode the hook answered
0 of 25,112 calls in the child Market and 0 of 36,736 in child Kakariko. With the callback and site row removed,
the lifted audio routine runs directly.

For each active stage of an unmuted effect, the kit requires a signed length of 1 through 2^24 cells and every
entry read or write position in `[0, length)`, including the separate stage-one cell read position. The hook also
assigns this decline reason to unequal guest-to-host address biases, which the production host's single window rules
out. The play logs count the shared reason without recording the stage, line, length or position. All 320 ordinary
offline fixtures enabled both stages and met the bounds. Their timing below measures that input domain.

An amended kit needs a failing play entry to identify the field and its meaning. Specify the actual cells accessed
from that entry, how each cursor advances and wraps, and the mapped storage those accesses require. Preserve the
entry cursor for its first access and decline before writing if any access cannot be validated.

## Main parts

- `kernels/`: the kernels, C written from the specs (`reverb_kernel.c` with its interface `reverb_kernel.h`;
  `fxt_kernels.c` with `fxt_kernels.h`: the calls' arguments and results by meaning). `build.rs` compiles them with
  `cc` (clang only, gnu11, no contraction, no strict aliasing, at the game's x86-64 level) into this crate, so they
  reach the game inside `liblongshot_rs.a`; `kernels/layout.c` measures the interfaces for `src/ffi.rs`'s test.
- `src/lib.rs`: the switch, `HOS_AB`, and `callbacks()`, the engine callbacks `game_core::engine` installs at start
  (none with `HOS_NATIVE_FX=0`); `end()` at the close; the float-mode gate and the image check for outputs.
- `src/reverb.rs` and `src/triggers.rs`: each piece's hook: its checks, the kernel, what it stores and hands back,
  check mode's compare. The reverb's and the angle fraction's are installed nowhere (no row in `ENGINE`, no site row).
- `src/stats.rs`: the counts, the `fx` lines and the `fx declines` lines, over `native-hook`'s per-thread tables,
  totals, clock and lines. Each thread counts its calls in its own table and adds it to the run's totals every 256
  calls and when it ends, with no lock; a check-mode mismatch goes into the totals at once. The close has every
  mismatch and every call of the threads that ended, and leaves out at most 255 other calls of each worker still
  running.
- `src/ffi.rs` (the kernels' interfaces), `src/layout.rs` (the supported build's addresses, and the argument
  registers and guest fields the hooks read).

One piece can be left out alone: its row in `lib.rs`'s `ENGINE` and its site's row in `game/sites/sites.toml`.

## Callback cost

Median nanoseconds per call on a Ryzen 9 5900X running Windows 11. The offline harness ran 320 ordinary inputs
per piece through main's lift and the branch's production site with the switch off and on, interleaving all three
variants on one core per run. Total CPU use averaged below 10% during each accepted run. The trigger runs
used logical core 6. The historical reverb timing used core 14 and reports the median of three run medians. These
are against `main` before #2235; against `main` @ `fe0f4577d` the angle fraction's kernel alone is slower than the lift
(above), and its row is history.

| Site | Main | Off | On | Rounds |
|---|---:|---:|---:|---:|
| `fx.angle` (unwired since) | 115.78 | 125.48 | 86.46 | 51 |
| `fx.emitterAxes` | 90.27 | 89.40 | 60.70 | 51 |
| `fx.reverb` | 34,650.63 | 34,153.37 | 10,861.35 | 3 runs of 9 |

The trigger hooks borrow the argument registers on ordinary calls and take a full register snapshot in check mode.
The emitter keeps the matrix and axes in fixed-size buffers. It validates both destinations before the kernel runs,
then writes and marks the same two ranges in guest order. Both triggers count only their outcome, in the thread's own
table.

**Reads.** On a call it answers, a hook reads guest memory only on pages the game's routine also reads on that call,
or in the game's image, which is always committed. It may copy whole spans whose ends the routine reads (the emitter's
matrix, the angle's point, frame and table row), so it can read some bytes the routine skips, but it never touches a
page the routine would not, so it cannot commit memory or fault where the routine would not. A read the routine may
not make on the call is either in the image or a guarded copy that fails instead of faulting (check mode's copies of
the emitter's destinations, the unwired reverb's heap fields). Writes match the routine's byte for byte.

The angle's hook (unwired) reads the arctangent table's cell on every call, though the routine reads it only for a
point off the axis's origin (which only the kernel's sums tell), and the near limit only on the spread's path, the one
path the routine reads it on and the kernel uses it on (the kernel is given +0 on the others). Both are words of the
game's image, which is committed whole when the game starts and never given back: `image_read` (`src/lib.rs`) copies
them from the window, a read that cannot fault or commit a page, as `host_sys::mem::copy_out`'s cannot, without its
system call.

The reverb's hook (unwired) reads the enable flag, the buffer block and the object's reverb part with the non-faulting
`host_sys::mem::copy_out`, and its image constants with `image_read`: the routine does not read every one of those
bytes on every call (a muted effect or a stage that is off leaves its lines' fields unread). Its table crosses a page
boundary; a part that cannot be read declines the call before any guest write.

## The compiler

`build.rs` builds the kernels by native-build's rule (`game/crates/native-build`): always with clang (the compiler
cargo is given for the target when it is clang, else the clang the game's build needs; MSVC is refused), whatever
compiler the rest of the build is given. The reverb's kernel sets the whole x86 float control word (round to nearest,
every exception masked, flush-to-zero and denormals-are-zero as FZ says) around its float operations and reads back the
exception flags it raises; the trigger kernels only save and restore it, and their hooks enter them at its default word
(below). Each was proven exact as clang builds it.

The trigger kernels are built at the game's level (`-Ctarget-cpu`'s; the target's baseline when cargo is run without
one) and have plain x86-64 forms beside their AVX and FMA ones: they answer at every level. The reverb's kernel works
with AVX2 and FMA only: it is built for x86-64-v3 under a name of its own (`fx_reverb_process_v3`) and called only on a
CPU that has both in offline tests (`src/ffi.rs`, `reverb_fast`).

## The float status

As the cloth's (`game/crates/cloth/src/lib.rs`, `gate_open` and `FPSR_IN`): the kernels run with flush to zero as the
guest thread has it, behind the float-mode gate (FPCR at its default but FZ). The lift computes the game's floats with
none of FPSR's cumulative flags raised (`builder/crates/sem/src/fp.rs`), so the reverb's kernel is told every one of
them is set already (it reports none), the trigger kernels' report of what they raise is not used, and FPSR is left as
it was. Check mode compares FPSR and FPCR against the lifted code's: both leave them as they were.

Each trigger hook calls its kernel inside `native_hook::fp::at_default`: MXCSR at its default word (`0x1F80`, the
caller's flags kept) for the call, the caller's whole word put back after. Since `LONGSHOT_FP_NATIVE` (#2235) a game
thread's MXCSR follows FPCR.FZ, `0x9FC0` (FTZ and DAZ) while the game runs with FZ, and the trigger kernels only save
and restore it, so without the guard they would compute under a word their offline proofs never entered them at. The
guard is one a hook call, around the kernel alone, in on and check mode alike; check mode's lifted run stays outside it,
at the thread's word. A test runs both hooks at `0x9FC0` and at `0x1F80` and finds the same answer and bytes, the kernel
entered at the default, and the caller's word back (the angle's hook, unwired, as the test runs it). The reverb's
kernel sets its own whole word.

## Code mods (ExeFS patches)

Patched code runs translated (native-hook's README): a hook answers only while `native_hook::Stock` says no ExeFS
patch of the build writes a byte of the code its kernel stands in for. What a patch meets, file by file, when the build
collects it (`build-driver`'s `clashes::refuse`, hooks.md "ExeFS patch mods"), and at run time:

- A patch that writes any word an `fx.*` site is found or placed by is refused whole: the build leaves that patch file
  out (the Mods tab says "cannot be applied"), whatever `HOS_NATIVE_FX` is. Every position of a signature or a guard
  counts, a masked one too. The emitter's signature covers its entry and +0x4, with a guard at +0x14 (the unwired
  angle fraction has no site, so no word of its routine is refused). A patch that makes a signature match a second
  place is also refused. Several files that only together stop a site stop the lift.
- A patch that writes any other word of a piece's code goes in, and that piece's every call runs the patched code
  translated, counted in its `fx declines` line as "code: patched or unknown code" (in check mode too, uncompared).
  A piece's code is its routine, whole (layout.rs's `EMITTER_CODE` and `ANGLE_CODE`: neither calls anything), and for
  the reverb the routine and the sample helper its kernel stands in for (`REVERB_CODE`); the lengths are the lift's
  function table's. A build with no patch ranges (`exefs_ranges.txt`) is unknown: every call runs translated.

## Used by / uses

Used by `game-core` (its engine callbacks) and `longshot-game` (`end()` at `game_shutdown`). Uses `host-sys` (guest
memory, the loaded image's span, the log, the switches, running the lifted routine), `game-sites` (the sites) and
`native-hook` (what a native area's hooks share: the registers, checked guest memory, check mode's compares, the
counts, the declines' lines).

## Tests

```
cargo test -p fx
```

On the stand-in host, game-free: which callbacks the switch installs, what each hook writes and hands back against its
kernel on the same bytes (guest memory at 64 GB and just below 2^39), the declines and their reasons, patched or
unknown code left to the translation (each piece, check mode too), `HOS_AB`, flush-to-zero and FPSR, check mode's
compare catching planted faults, the counts' lines, and the interfaces' layout against the C compiler's. Exactness
against the game's own routines is held offline in an Arm emulator: it needs the game.
