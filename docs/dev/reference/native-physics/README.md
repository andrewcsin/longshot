# Native physics: routines of the narrow phase, the solver and the broadphase boxes

Two routines of the game's physics run on host kernels behind `HOS_NATIVE_PHYSICS`: the box of a convex vertex set and
the box of the EPA's points. Six more kernels remain available for offline checks. Each kernel was written from a
behavioural spec, and each hook answers a whole function and hands back only what a caller can see. The kernels are in `game/crates/physics/kernels/`.
The crate's `build.rs` compiles them into the game's Rust. The hooks are in `game/crates/physics/src/`.

## The pieces

| Piece (folder) | Game routine | Site | What the hook hands back |
|---|---|---|---|
| Vertex box (`vbox`) | f_81746440, whole | `physics.vertexBox` | the box (two corners of four singles) |
| World box (`worldbox`) | f_81a040bc with the transform composition f_8170341c it calls, whole | Unwired | the box |
| Body box (`bodybox`) | f_817d9d80 with what it calls for the three common shape kinds, whole | Unwired | the body's 192 bytes as the routine leaves them, the stream records it appends and their blocks' headers, QC in FPSR when it saturates |
| Contact (`contact`) | f_81779980, whole | Unwired | the solver record, the pair cache's rows, on one path the property record's flag byte |
| EPA box (`epabox`) | f_8170a4e0, whole | `physics.epaBox` | the box |
| Support (`support`) | f_817472e0, whole | Unwired | the support point and its label (16 bytes) |
| Relative placement (`relxf`) | f_817036a0, whole | Unwired | the 80-byte placement |
| Triangle (`triangle`) | f_80171a90, whole | Unwired | the shape's vertex, plane and mark arrays, four of its fields and the shape address in x0 |

Every installed site is an `entry` site that can return. Declined calls and unwired routines run lifted.

Since `main`'s #2235 (`LONGSHOT_FP_NATIVE`, its lifted float code without the per-operation NaN checks) three pieces
are slower than main's lift as bare kernels (main's own object of the routine against the kernel, 2,000 kit cases, 51
interleaved rounds, medians, before the hook's own cost):

- relative placement: slower (35.02 against 25.27 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift,
  offline bench), left unwired;
- triangle: slower (41.07 against 20.72 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline
  bench), left unwired;
- support: slower (20.07 against 19.74 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline
  bench), left unwired.

The production-hook timing against `main` @ `fe0f4577d` (main's object, the release callback with the float-control
guard, every arm at the game thread's MXCSR for the case's FZ; three interleaved trials of 28 rounds, the same sign in
every trial; medians) finds one more piece slower, the hook's own cost and the guard counted:

- world box: slower (51.30 against 43.00 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left
  unwired.

Each piece has its own kernel and Rust module. The installed pieces also have rows in `lib.rs`'s `ENGINE` and
`game/sites/sites.toml`. The tolerance test of three vectors (f_803be11c) was given a kit too; it measured slower
than main's lift and is not in this change (neither its kit nor a kernel).

## What a hook hands back

The rule, from the review of #2036: memory, the return value and the callee-saved registers are what a caller can see.
A hook writes those, and no other register and no flags.

Each kit's writer listed every caller of its routine (direct calls, tail transfers, and for the world box and the
support point the shape registry's slots and the collision records that call through them) and followed each
continuation from the return address over the caller's code (every path, into direct callees) until each register
the routine changes was written again. No caller reads a caller-saved register or a flag the routine leaves before
writing it, but for the triangle set-up's x0 (its result, the shape's address, which all 40 of its callers read): the
hook sets it. Reads a compiler cannot mean were set aside: a variadic logger saving its argument registers into its
own frame (the formats on those paths have no conversion), and the lift's reloads of its register cache.

What the routines leave below the stack pointer, and whether anything reads it:

- the vertex box, the EPA box, the support point, the relative placement and the triangle set-up are leaves with no
  frame: they leave nothing there;
- the world box (112 bytes: its composed transform and saved registers), the body box update (a 304-byte frame, its
  callees' below) and the contact set-up (0x1e0 bytes): a probe that ran each routine from its kit's cases and then
  the code after its return (its callers and theirs), recording every load of a byte the frame left before something
  wrote it again, found no reader that the game's code makes (each lead it raised was checked by hand and came from
  the probe's own stand-in state); the hooks leave those bytes as they were;
- the hooks with a frame check it before anything: the stack pointer 16-byte aligned, the frame wholly in the window
  and outside the game's image (else the routine runs lifted, faulting where the Arm would), and decline a call whose
  input or output meets it (the body box's hook through its resolvers over 416 bytes below the stack pointer, its frame
  and the deepest callee it absorbs; the world box's and the contact set-up's kernels themselves, given the stack
  pointer).

The hooks check, before anything is written, what each kernel's interface leaves to its caller: every range read or
written in the guest window (64-bit addresses, by the host's range check), nothing written in the game's loaded image
(each region the routine may write is found from its arguments and refused there before the kernel runs; the kernels
given a writable resolver are refused it there too), and the module's data each kernel takes (the initial bound, the
physics constants block through its cell, the shape registry through its cell, the support point's tables, the
triangle's unit pair) read at each call. A call that fails a check runs lifted.

On a call it answers, a hook reads guest memory only on pages the game's routine also reads on that call (or in the
game image, which is always committed), so it cannot commit memory or fault where the routine would not; where it
cannot know that in advance it uses a guarded copy or declines. Writes match the routine's byte for byte. Its ordinary
loads are the routine's own, and its kernels' ranges lie on the routine's pages. The body box's guarded probes
(`copy_out`) read stream words the routine follows only on the path that appends to that stream: they cannot fault or
commit a page, and a word they cannot copy declines the call (the crate's README, "Reads").

## The hooks are hook sites

[hooks.md](../hooks.md) defines the forms. The two native physics entry rows of `game/sites/sites.toml` say what each is
and where it is in the supported build. Each signature is the routine's first reads of its arguments (at most four
words, each found once in the image). The vertex box's and the EPA box's guard is the initial bound's address being
formed (two words: the page's, its page bits masked, and the low bits'). An unwired piece has no row. An ExeFS patch that changes any of those words is refused by the clash check, as for the other rows.
The callbacks in `src/layout.rs` name addresses from the supported build, and only that build installs them.
With `HOS_NATIVE_PHYSICS=0`, the sites run lifted and each site still checks its flag.

## The float status

As the cloth's: the kernels run with flush to zero as the guest thread has it (FPCR.FZ), behind the float-mode gate
(FPCR at its default but FZ). The lift computes the game's floats with none of FPSR's cumulative IEEE flags raised
(`builder/crates/sem/src/fp.rs`), so each kernel is told every IEEE flag is set already and reports none, and FPSR is
left as it was. The lift does keep QC, the saturation flag: the body box update's saturating narrowing of its
quantised margins sets it when it saturates, and its kernel reports that (its kit was amended to compare it) so the
hook ORs it into FPSR.

Where flush to zero makes the Arm and main's lift store different values, each kernel declines: a product (or a
quotient, or a double narrowed to a single) whose exact value lies in `[2^-126 - 2^-150, 2^-126)` gives a zero of its
sign on the Arm, which flushes before rounding, and the smallest normal in the lift, which rounds first. Each kit was
amended on 2026-12-05 to make that class a required decline, and its check finds the class in the game's own routine
and fails any answer to it. The lifted code then gives main's result.

Since main's #2235 the lift gives a NaN that an add, subtract, multiply, divide, fused multiply-add or square root makes
(both operands NaNs, or an invalid operation such as infinity times zero) x86's bits, not the Arm's; a NaN that only
comes through from one operand is the same on both. The vertex box and the relative placement (since unwired) could
answer such a call with the Arm's bits: they decline it (`nan`) before any store (2026-12-07). Their checks find the routine's operations
in the game's own image, mark a call where Unicorn's run makes such a NaN, and fail any answer to it.

## How the kernels were made

A kit was written first for each: `SPEC.md` (what the routine computes: the data, every case, every formula, the
order of the float operations where the bits depend on it; no instruction names, registers, addresses or branch
layout), `INTERFACE.md` and a header (arguments and results by meaning, no register of the game's), and a pass / fail
check that runs the game's own routine from the user's dump under Unicorn. Which registers carry each input is the
hooks' (`src/layout.rs`), not the kits'.

| Kit | Written by |
|---|---|
| `vbox` | Codex gpt-6.2-astra, session `01a246c4-8fe9-7df3-97f3-24210a2a33a2` (runs `kit-vbox-astra-a3bc949a`, `vbox-spec-fix`, `vbox-amend`: the kit, its wording fixes after a review, the narrowing decline) |
| `worldbox` | Codex gpt-6.2-astra, session `01a24704-1fc1-74d3-beb8-63fde20003e9` |
| `bodybox` | Claude Opus, a kit-writing agent of the run (`p2-kit-bodybox`, no session id recorded), which also made the QC amendment |
| `contact` | Claude Opus, a kit-writing agent of the run (`p2-kit-contact`, no session id recorded) |
| `epabox` | Codex gpt-6.2-sol, session `01a2472b-b584-7331-9f09-44d26c778f5c` (runs `kit-epabox-sol-2019e6f0`, `kit-epabox-2`) |
| `support` | Codex gpt-6.2-astra, session `01a246e6-ce20-7a71-bda8-0bc45c306b06` |
| `relxf` | Codex gpt-6.2-astra, session `01a24704-ef08-7eb1-9fd9-d856e6f8c693` |
| `triangle` | Claude Opus, a kit-writing agent of the run (`p2-kit-triangle`, no session id recorded) |

The flush-to-zero class above was added to the vertex box's (its product decline), the world box's, the body box's,
the support point's, the relative placement's and the triangle's kits by a separate Claude Opus agent of the run (no
session id recorded), which had read the routines as a kit writer does and wrote no kernel. The vertex box's narrowing
decline and the EPA box's class were their own kit writers'; the contact set-up's spec already keeps every value of a
done call away from the boundary (its section 1.3).

The kernels were then written on 2026-12-05, each by a separate, fresh run given only its kit (`SPEC.md`,
`INTERFACE.md`, the header, the check's description) and the check's output: pass or fail, and for a mismatch the
case's inputs, the expected bytes and the kernel's, the same feedback the cloth's kernels were written with (#2036).
None was given game code, its disassembly or a dump; the expected bytes of a failed case are the only game results a
run could see, and only through that output. `BRIEF.md` in each folder holds the prompt of every pass that wrote the
kernel, first pass first.

The specs hold no instruction words, registers or addresses of the routines, but they do name numeric values the
routines compute with, as part of the behaviour: single encodings such as the body box's `SPEED_SCALE` and
`SWEEP_RATIO`, the contact set-up's `0x5f7f0000` bound and `0x1fbb4000` square-root estimate, and the words of the
body box's stream records (`0x03000010`). The kernels written from them carry the same values.

The kernels began as fresh passes given their kits alone. Where a kit was amended after an earlier kernel was
written (the flush-to-zero class, the body box's QC, the support point's ties), a fresh run from the amended kit
replaced that kernel. The support speed pass used the fresh Grok kernel from `support-fresh-grok-a2e09501`
(session `01a2486e-f0a8-7270-b616-387c91a9f0f0`) as its starting point.

| Kernel | Run | Session |
|---|---|---|
| `physics_vbox.c` | Codex gpt-6.2-sol: `vbox-fresh-sol-189c3e94`, a single fresh pass from the amended kit | `01a24828-3d4a-7682-b8ca-a13a0b236777` |
| `physics_worldbox.c` | Codex gpt-6.2-sol: `worldbox-sol-2204fdd8` (it already declined the class the later amendment requires: it passes the amended check) | `01a2471d-da20-7623-841f-a7b002fa209a` |
| `physics_bodybox.c` | Codex gpt-6.2-astra: `bodybox-fresh-astra-b3fa7387`, a single fresh pass from the amended kit | `01a24828-3d05-7fa2-9b31-0a369843cd3b` |
| `physics_contact.c` | Codex gpt-6.2-astra: `contact-astra-b4e194c8` | `01a246f2-d6c3-70d2-abfa-d93db23e415c` |
| `physics_epabox.c` | Codex gpt-6.2-sol: `epabox-sol-45dbf2ff` (a fresh run after the first, `epabox-sol-57804b68`, met an error in the kit, since fixed) | `01a24755-c0f5-7562-b26a-112fe034e681` |
| `physics_support.c` | Codex gpt-6.2-astra, `supspeed-fresh-astra-1`. Speed pass on the fresh kernel from the amended kit | `01a2494e-b63e-7ec1-ac86-b873de5f28a1` |
| `physics_relxf.c` | Grok grok-4.7: `relxf-fresh-grok-b4e2eb8d`, a single fresh pass from the amended kit | `01a2489c-1bb3-7601-a9b7-e5c4326c929f` |
| `physics_triangle.c` | Codex gpt-6.2-sol: `triangle-fresh-sol-76d908a2`, a single fresh pass from the amended kit | `01a2483e-2ad8-7bb1-806b-c53e74b930a2` |

Kit writer and kernel writer were never the same session. The kernels went into this crate as the runs left them (the
headers are the kits' current ones, whose comments name each decline's class; line ends made LF).

Each folder holds the kit as it stands (`SPEC.md`, `INTERFACE.md`) and, where it differs, the wording the kernel's
last writer was given (`SPEC-as-given.md`, `INTERFACE-as-given.md`): for the world box, the wording before the
flush-to-zero amendment (its kernel already declined the class: it passes the amended check); for the contact set-up,
wording edits after a spec review (text only: the kernel passes the same check against the game's routine under
either wording).

## What was proven

1. **The kernels against the game's routines** (2026-12-05): each kernel's exact gate, four seeds of 20,000 cases,
   FPCR 0 and FZ, data at 64 GB and just below 2^39, the x86-64-v3 and plain x86-64 builds: 0 mismatches (the world box
   on its check as it stood, then no answer to the flush-to-zero class on the amended one), and each kit's planted
   faults caught by its check (the support point's check extended for ties of subnormal products under flush to
   zero). The support speed pass subsequently passed all 16 configurations in its exactness gate.
2. **The hooks against the game's routines**: the crate's own callbacks (on the stand-in host, through
   `game_sites::Handler`), started from every state the kits' checks start the game's routine from (their case
   generators and probes, both float modes, both placements), against Unicorn running the game's routine from the
   user's dump; seeds 11 and 31, 20,000 cases a setting: 0 mismatches. Answered: every compared byte of memory (the
   routine's frame below the entry stack pointer aside), x19-x29, SP, the low halves of v8-v15 and the triangle's x0
   equal to the Arm's; every other register as given; FPSR as given, ORed with QC where the Arm raised it. Declined:
   nothing written, every register as given. A call the Arm faults on is never answered. A broken copy of each kernel
   (a corner, a word or a write wrong or dropped) shows mismatches through the same path. The support hook proof
   used the original fresh kernel.
3. **In the game** (2026-12-06): a build of all nine native areas merged (`native/all`), every native switch at
   `check`, a few minutes each in the child Market and the child Kakariko: **0 mismatches** in both runs. In the
   Market the vertex box answered 1,820,327 calls, the world box 868,075, the EPA box 49,344 and the relative placement
   583,126, all of their calls; Kakariko the same pattern. The contact set-up, still installed in that build, answered
   none of its calls, and its site was removed (see
   [Contact in play](../../../../game/crates/physics/README.md#contact-in-play)); the body box was off. The relative
   placement was unwired after `main`'s #2235 (slower as a bare kernel, above), and the world box too (slower
   through the production hook, above).
4. **CPU in the game**: the merged build with `HOS_AB` flipping `HOS_NATIVE_PHYSICS` within one run, the frame rate
   capped at 60, the game process's CPU time split by A/B side, the child Market: **−0.17 %** with the switch on (mean
   of three runs, before `main`'s #2235), within what this method resolves (an A/A run varies by about ±1 %). Offline,
   through the production hook, each wired piece takes less time a call than main's lift
   ([hook costs](../../../../game/crates/physics/README.md#hook-costs)).

The checks are not in this repository: they need a dump of the game.

## Testing

1. `cargo test -p physics`: the hooks on the stand-in host (what each stores and hands back against its kernel on the
   same bytes, the declines and their reasons, an output in the game's image, the float-mode gate, `HOS_AB`,
   flush-to-zero, the body box's QC and its frame, the frames' alignment and reach, each wired piece over patched or
   unknown code, the support point's patched policy, the marks of what each call wrote, check mode's compare on every piece and the planted faults it must catch: a wrong
   byte, a dropped write, a lifted routine that differs or that finds its memory touched, a wrong x0, a missing QC; a
   call it could not copy left uncompared, one detailed line for two mismatches, a nested call's counts; another game
   build, the counts' lines, the interfaces' layout). Where a site is placed is
   checked by `cargo test -p sites` and `longshot-builder dev sites`.
2. A build, then the game with `HOS_NATIVE_PHYSICS=check` where bodies collide (the child Market: its crowd, the
   player against walls and the ground): every `MISMATCHES` count in the `physics` lines must be 0; the
   `physics declines` lines at the close say why calls ran lifted.
3. Speed: main against the change, and the change with `HOS_NATIVE_PHYSICS=0` against main; `HOS_AB=HOS_NATIVE_PHYSICS=0`
   flips it within one run. The offline production-hook medians decide which pieces ship wired
   ([hook costs](../../../../game/crates/physics/README.md#hook-costs)).

## Open points

- Patched code runs translated: a wired piece answers only while no ExeFS patch of the build may write a byte of its
  routine or of a routine its kernel absorbs (the crate's README, "Code mods"). The unwired pieces name no code yet:
  each is wired with it.
- Check mode runs each kernel on private copies of the memory it is given (`src/shadow.rs`), so the lifted routine
  always runs on memory as the call found it; a call whose regions cannot all be copied is not counted as compared.
- A Linux build and run remain open.
