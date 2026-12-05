# physics

Routines of the game's physics on host kernels (`HOS_NATIVE_PHYSICS`, on by default): the convex vertex set's box, the
oriented box's world box, the body box update at the solver's last substep, the contact set-up, the EPA points' box,
the relative placement of two transforms and the narrow phase's triangle set-up run on host code that gives the game's
results bit for bit, and the lifted code runs whatever a kernel declines. The small convex shape's support point is
written and tested but not installed (`src/lib.rs`'s `UNWIRED`: its kit's check is being extended for ties of
subnormal products under flush to zero). What each piece is, how its kernel was written and what was proven:
[docs/dev/reference/native-physics](../../../docs/dev/reference/native-physics/README.md).

## Main parts

- `kernels/`: the kernels, C written from the specs, one file a kit (`physics_vbox.c`, `physics_worldbox.c`,
  `physics_bodybox.c`, `physics_contact.c`, `physics_epabox.c`, `physics_support.c`, `physics_relxf.c`,
  `physics_triangle.c`), each with its interface header (the call's arguments and results by meaning). `build.rs`
  compiles them with `cc` (clang only, gnu11, no contraction, no strict aliasing, at the game's x86-64 level) into
  this crate, so they reach the game inside `liblongshot_rs.a`; `kernels/layout.c` measures the interfaces for
  `src/ffi.rs`'s test.
- `src/lib.rs`: the switch, `HOS_AB`, the float-mode gate, the guest-memory resolvers the kernels are given (the
  routine's own frame refused; outputs outside the game's loaded image), and `callbacks()`, the engine callbacks
  `game_core::engine` installs at start (none with `HOS_NATIVE_PHYSICS=0`; `ENGINE`, the installed ones, `UNWIRED`,
  the ones not installed yet and why); `end()` at the close.
- `src/whole.rs`: the hook of a whole function, which every piece is (entry sites): the gate, the routine's frame
  (aligned, in the window, outside the image), the regions the routine may write refused in the game's image before
  any store, the kernel, the marks of what it wrote, x0 and FPSR's QC handed back, and check mode's compare.
- `src/shadow.rs`: check mode's private copies: a checked call's kernel runs on copies of the memory it is given, so
  the lifted routine runs on memory the kernel never touched. `src/vbox.rs`, `worldbox.rs`, `bodybox.rs`, `contact.rs`, `epabox.rs`, `support.rs`,
  `relxf.rs` and `triangle.rs` are each piece's own: its arguments, the module's data it is given, the regions it may
  write.
- `src/stats.rs`: the counts (a call's published whole into its thread's table; a thread's table merged into the
  retired totals when it ends; one coherent snapshot for every line), the `physics` lines and the `physics declines`
  lines, over `native-hook`'s clock, lines and tables.
- `src/ffi.rs` (the kernels' interfaces), `src/layout.rs` (the supported build's addresses, and the argument registers
  and guest fields the hooks read).

## One piece out

A piece is its line in `lib.rs`'s `ENGINE`, its module in `src/`, its file in `build.rs`'s `KERNELS` and its rows in
`game/sites/sites.toml` and `builder/crates/sites/tests/site_owners.txt`. Taking those out leaves the other pieces as
they are (the EPA box and the body box take the initial bound's reader from `vbox.rs`; keep that function if the
vertex box goes); its `Piece` in `stats.rs` then counts nothing (take it out too, with its name). A piece measured
slower than the lift comes out this way.

## The compiler

`build.rs` builds the kernels with clang only: a compiler named for the target (`CC_<target>`, `TARGET_CC`, `CC`) is
kept and refused unless it is clang; with none named, cc's default if it is clang, else `clang` from PATH (a Linux
system whose `cc` is GCC), else an error naming the compiler. The kernels were written and proven with clang; five of
them set the x86 float control (MXCSR: flush to zero for a stretch) and put it back, in an order kept by what clang
honours. Each kernel is exact at x86-64 and at x86-64-v3 (its interface asks both). Longshot's toolchain is clang on
both platforms (tools.lock's llvm-mingw on Windows, clang on Linux).

## The float status

As the cloth's (`game/crates/cloth/src/lib.rs`, `gate_open` and `FPSR_IN`): the kernels run behind the float-mode gate
(FPCR at its default but FZ), FZ as the guest thread has it. The lift computes the game's floats with none of FPSR's
cumulative IEEE flags raised (`builder/crates/sem/src/fp.rs`), so a kernel is told every one of them is set already
(`FPSR_IN`) and reports none. The one flag the lift keeps is QC (saturation): the body box update's kernel reports it
when the routine's saturating narrowing saturates, and the hook ORs it into FPSR. Check mode compares FPSR against the
lifted code's.

Where flush to zero makes the Arm and the lift store different values (a product or a narrowing just below the
smallest normal single: the Arm flushes before rounding, the lift after), every kernel declines the call, and the
lifted code gives main's result.

## Code mods (ExeFS patches)

Longshot has no way for a native hook to stand aside for a code mod that changes its routine (the cloth has the same
gap). What a patch meets, file by file, when the build collects it (`build-driver`'s `clashes::refuse`, hooks.md
"ExeFS patch mods"), and at run time:

- A patch that writes any word a `physics.*` site is found or placed by (its signature words, its guard words, the
  entry of each of the routines), or that makes a signature match a second place, is refused whole: the build
  leaves that patch file out (the Mods tab says "cannot be applied"), whatever `HOS_NATIVE_PHYSICS` is.
- A patch that writes any other word of the routines, or of what their kernels absorb (the world box's transform
  composition `f_8170341c`; the body box update's rotation `f_80168130`, its shape box routines `f_8173e2ac`,
  `f_81746440`, `f_81a040bc`, `f_8170341c`, `f_8174bb00`), goes in. The hooks do not see it: with `HOS_NATIVE_PHYSICS` on, the kernel answers for the
  routine as shipped, not as patched; `HOS_NATIVE_PHYSICS=0` runs the patched code. Check mode would report its
  differences as mismatches.
- The support point's grouping policy (four bytes of the module's data its routine follows) is the exception: its hook
  asks the host whether any ExeFS patch of the build writes them (`host_sys::info::exefs_overlaps`) and runs the
  routine lifted when one does or the host cannot tell.
- Whether such a patch should make the hooks stand aside, and how, is a question for the maintainers.

## Used by / uses

Used by `game-core` (its engine callbacks) and `longshot-game` (`end()` at `game_shutdown`). Uses `host-sys` (guest
memory, the log, the switches, running the lifted routine), `game-sites` (the sites) and `native-hook` (what a native
area's hooks share: the registers, checked guest memory, check mode's compares, the counts, the declines' lines).

## Tests

```
cargo test -p physics
```

On the stand-in host, game-free: which callbacks the switch installs, what each hook writes and hands back against
its kernel on the same bytes (guest memory at 64 GB and just below 2^39), each hook's decline of an input outside the
window with nothing written, an output in the game's image declined before any store, the float-mode gate, `HOS_AB`,
flush to zero, the body box's QC and its frame, the frames' alignment and reach, the body box's unreadable block and
its lookup over its writes, the support point's patched policy, the marks of exactly what was written, check mode's
compare on every piece and the planted faults it must catch (a wrong byte, a write dropped, a lifted routine that
differs or that finds its memory touched, a wrong x0, a missing QC), a call it could not copy left uncompared, one
detailed line for two mismatches, a nested call's counts published with the outer one, the counts' lines, and the
interfaces' layout against the C compiler's. Exactness against the game's own routines is held offline in an Arm
emulator: it needs the game.
