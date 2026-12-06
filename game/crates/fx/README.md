# fx

The audio engine's reverb and two routines of the effect and sound triggers on host kernels (`HOS_NATIVE_FX`, on by
default): the reverb over a buffer of two, four or six channels, an effect's matrix split into unit axes and lengths,
and a sound's angle against an axis of the listener as a fraction between two limits run on host code that gives the
game's results bit for bit, and the lifted code runs whatever a kernel or its hook declines. What each piece is, how
its kernel was written and what was proven: [docs/dev/reference/native-fx](../../../docs/dev/reference/native-fx/README.md).

## Main parts

- `kernels/`: the kernels, C written from the specs (`reverb_kernel.c` with its interface `reverb_kernel.h`;
  `fxt_kernels.c` with `fxt_kernels.h`: the calls' arguments and results by meaning). `build.rs` compiles them with
  `cc` (clang only, gnu11, no contraction, no strict aliasing, at the game's x86-64 level) into this crate, so they
  reach the game inside `liblongshot_rs.a`; `kernels/layout.c` measures the interfaces for `src/ffi.rs`'s test.
- `src/lib.rs`: the switch, `HOS_AB`, and `callbacks()`, the engine callbacks `game_core::engine` installs at start
  (none with `HOS_NATIVE_FX=0`); `end()` at the close; the float-mode gate and the image check for outputs.
- `src/reverb.rs` and `src/triggers.rs`: each piece's hook: its checks, the kernel, what it stores and hands back,
  check mode's compare.
- `src/stats.rs`: the counts (a call's published whole into its thread's table; a thread's table merged into the
  retired totals and freed when it ends; one coherent snapshot for every line), the `fx` lines and the `fx declines`
  lines, over `native-hook`'s clock, lines and tables.
- `src/ffi.rs` (the kernels' interfaces), `src/layout.rs` (the supported build's addresses, and the argument
  registers and guest fields the hooks read).

One piece can be left out alone: its row in `lib.rs`'s `ENGINE` and its site's row in `game/sites/sites.toml`.

## Callback cost

Median nanoseconds per call on a Ryzen 9 5900X running Windows 11. The offline harness ran 320 ordinary inputs
per piece through main's lift and the branch's production site with the switch off and on, interleaving all three
variants on one core per run. Total CPU use averaged below 10% during each accepted run. The trigger runs
used logical core 6. Reverb used core 14 and reports the median of three run medians.

| Site | Main | Off | On | Rounds |
|---|---:|---:|---:|---:|
| `fx.angle` | 115.78 | 125.48 | 86.46 | 51 |
| `fx.emitterAxes` | 90.27 | 89.40 | 60.70 | 51 |
| `fx.reverb` | 34,650.63 | 34,153.37 | 10,861.35 | 3 runs of 9 |

The trigger hooks borrow the argument registers on ordinary calls and take a full register snapshot in check mode.
The emitter keeps the matrix and axes in fixed-size buffers. It validates both destinations before the kernel runs,
then writes and marks the same two ranges in guest order. Both triggers publish only the counters for their outcome
under the thread's existing sequence number.

The reverb reads the enable flag, buffer pointers, effect snapshot and image constants with `hook_read`. Its table
crosses a protection-page boundary. Both portions go into the same private constants before the kernel can run.
An unreadable portion declines the call before any guest write.

## The compiler

`build.rs` builds the kernels with clang: the compiler cargo is given for the target when it is clang, else (none given,
GCC the default, as on many Linux PCs) `clang` from PATH; otherwise it stops with an error naming the compiler. The
kernels set the x86 float environment (flush-to-zero, denormals-are-zero, and the exception flags they read back)
around their float operations and were proven exact as clang builds them. Longshot's toolchain is clang on both
platforms (tools.lock's llvm-mingw on Windows, clang on Linux).

The trigger kernels are built at the game's level (`-Ctarget-cpu`'s; the target's baseline when cargo is run without
one) and have plain x86-64 forms beside their AVX and FMA ones: they answer at every level. The reverb's kernel works
with AVX2 and FMA only: it is built for x86-64-v3 under a name of its own (`fx_reverb_process_v3`) and called only on a
CPU that has both, asked once at run time (`src/ffi.rs`, `reverb_fast`). A release is built at x86-64-v3, a release's
CPUs have both, and its reverb calls are answered; on a CPU without them every reverb call runs lifted, its no-ops
too (the reason, "kernel: this build has no AVX2 and FMA", in the `fx declines` line).

## The float status

As the cloth's (`game/crates/cloth/src/lib.rs`, `gate_open` and `FPSR_IN`): the kernels run with flush to zero as the
guest thread has it, behind the float-mode gate (FPCR at its default but FZ). The lift computes the game's floats with
none of FPSR's cumulative flags raised (`builder/crates/sem/src/fp.rs`), so the reverb's kernel is told every one of
them is set already (it reports none), the trigger kernels' report of what they raise is not used, and FPSR is left as
it was. Check mode compares FPSR and FPCR against the lifted code's: both leave them as they were.

## Code mods (ExeFS patches)

Longshot has no way for a native hook to stand aside for a code mod that changes its routine (the cloth and the crowd
have the same gap); for this round that is documented, not engineered, by decision. What a patch meets, file by file,
when the build collects it (`build-driver`'s `clashes::refuse`, hooks.md "ExeFS patch mods"), and at run time:

- A patch that writes any word an `fx.*` site is found or placed by is refused whole: the build leaves that patch file
  out (the Mods tab says "cannot be applied"), whatever `HOS_NATIVE_FX` is. Every position of a signature or a guard
  counts, a masked one too. The words: `fx.reverb`'s entry, its signature at +0x14, +0x18 and +0x1c, its guards at
  +0x24 and +0x2c; `fx.emitterAxes`'s entry and +0x4 (its signature) and its guard at +0x14; `fx.angle`'s entry (its
  signature) and its guards at +0xdc, +0xe0, +0x24c, +0x254, +0x25c and +0x264. So is a patch that makes a signature
  match a second place. Several files that only together stop a site stop the lift.
- A patch that writes any other word of the three routines, or of the reverb's sample helper (f_8372af30, whose work the
  reverb's kernel absorbs), goes in. The hooks do not see it: with `HOS_NATIVE_FX` on, the kernel answers for the
  routine as shipped, not as patched (the patch has no effect on the calls the kernel answers); `HOS_NATIVE_FX=0` runs
  the patched code. Check mode would report its differences as mismatches. A patch to the reverb's constants in the
  image is followed: the hook copies them at each call.
- Whether such a patch should make the hooks stand aside, and how (the build leaving the site out for a patched
  routine, or telling the game which functions code mods change), is a question for the maintainers.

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
kernel on the same bytes (guest memory at 64 GB and just below 2^39), the declines and their reasons, `HOS_AB`,
flush-to-zero and FPSR, check mode's compare catching planted faults, the counts' lines, and the interfaces' layout
against the C compiler's. Exactness against the game's own routines is held offline in an Arm emulator: it needs the
game.
