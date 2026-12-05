# Native physics: routines of the narrow phase, the solver and the broadphase boxes

Eight routines of the game's physics run on host kernels behind `HOS_NATIVE_PHYSICS`: the box of a convex vertex set,
an oriented box's world box, a body's box update at the solver's last substep, the contact set-up of the solver, the
box of the EPA's points, a small convex shape's support point, the relative placement of two transforms, and the
narrow phase's triangle set-up. Each is a whole function, each kernel was written from a behavioural spec, and each
hook hands back only what a caller can see. Seven are installed; the support point's hook is written and tested but
not installed (`lib.rs`'s `UNWIRED`) until a support kernel passes its kit's check as extended for ties of subnormal
products under flush to zero. This page says how the kernels were made, how they are hooked, what was
proven, and how to test a change. The kernels are `game/crates/physics/kernels/`, C compiled into the game's Rust by the
crate's `build.rs`; the hooks are the Rust of `game/crates/physics/src/` (`lib.rs`'s top comment is the short version).

## The pieces

| Piece (folder) | Game routine | Site | What the hook hands back |
|---|---|---|---|
| Vertex box (`vbox`) | f_81746440, whole | `physics.vertexBox` | the box (two corners of four singles) |
| World box (`worldbox`) | f_81a040bc with the transform composition f_8170341c it calls, whole | `physics.worldBox` | the box |
| Body box (`bodybox`) | f_817d9d80 with what it calls for the three common shape kinds, whole | `physics.bodyBox` | the body's 192 bytes as the routine leaves them, the stream records it appends and their blocks' headers, QC in FPSR when it saturates |
| Contact (`contact`) | f_81779980, whole | `physics.contact` | the solver record, the pair cache's rows, on one path the property record's flag byte |
| EPA box (`epabox`) | f_8170a4e0, whole | `physics.epaBox` | the box |
| Support (`support`) | f_817472e0, whole | `physics.support` | the support point and its label (16 bytes) |
| Relative placement (`relxf`) | f_817036a0, whole | `physics.relXf` | the 80-byte placement |
| Triangle (`triangle`) | f_80171a90, whole | `physics.triangle` | the shape's vertex, plane and mark arrays and four of its fields; x0 = the shape |

Every site is an `entry` site that can return. What stays translated: every call a kernel or its hook declines (the
reasons are in the `physics declines` lines), the body box update's calls for other shape kinds, a full stream block or
the continuous sweep, and the contact set-up's pairs the world's contact modifiers apply to (game code through a
table).

Each piece stands alone: its own kernel file, its own module in `src/` and its own row in `lib.rs`'s `ENGINE`, so one
can be left out (with its site's row in `game/sites/sites.toml`) without touching the others. The tolerance test of
three vectors (f_803be11c) has a kit too but is not wired: measured slower than main's lift.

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

## The hooks are hook sites

[hooks.md](../hooks.md) defines the forms. The eight `physics.*` entry rows of `game/sites/sites.toml` say what each is
and where it is in the supported build. Each signature is the routine's first reads of its arguments or of a cell the
hook reads too (at most four words, each found once in the image); the guards hold the module's data the hook names
where the routine forms or reads it (the initial bound's address, the constants' and the shape registry's cells, the
support point's tables, the triangle's unit pair) and, for the contact set-up, the frame pointer its stack arguments
are read through and its read of the record's address among them. The callbacks name this build's addresses
(`src/layout.rs`), so they are installed only when the game's build is the one it names: for another, the sites run
lifted. With `HOS_NATIVE_PHYSICS=0` no physics callback is installed: every site costs a flag's load.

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

Two kernels here (the support point's, the relative placement's) are, for now, amendment passes: where a kit was
amended after its kernel was written, a separate run given the amended kit was also handed the kernel the pass before
had written (no other kernel), to make it follow the amendment. That is not the method (a kernel's writer is given the
kit alone), so fresh single-pass runs from the amended kits are under way and replace them as each passes its gate, as
the vertex box's, the body box's and the triangle set-up's did.

| Kernel | Runs (first pass, then amendments) | Sessions |
|---|---|---|
| `physics_vbox.c` | Codex gpt-6.2-sol: `vbox-fresh-sol-189c3e94`, a single fresh pass from the amended kit | `01a24828-3d4a-7682-b8ca-a13a0b236777` |
| `physics_worldbox.c` | Codex gpt-6.2-sol: `worldbox-sol-2204fdd8` (it already declined the class the later amendment requires: it passes the amended check) | `01a2471d-da20-7623-841f-a7b002fa209a` |
| `physics_bodybox.c` | Codex gpt-6.2-astra: `bodybox-fresh-astra-b3fa7387`, a single fresh pass from the amended kit | `01a24828-3d05-7fa2-9b31-0a369843cd3b` |
| `physics_contact.c` | Codex gpt-6.2-astra: `contact-astra-b4e194c8` | `01a246f2-d6c3-70d2-abfa-d93db23e415c` |
| `physics_epabox.c` | Codex gpt-6.2-sol: `epabox-sol-45dbf2ff` (a fresh run after the first, `epabox-sol-57804b68`, met an error in the kit, since fixed) | `01a24755-c0f5-7562-b26a-112fe034e681` |
| `physics_support.c` | Grok grok-4.7: `support-grok-06a5f1a7`, `support-amend-grok-a1d04731` | `01a24712-ff40-7020-872a-f450a4e232a2`, `01a247b7-696a-7641-90a2-33b283dc4ffb` |
| `physics_relxf.c` | Grok grok-4.7: `relxf-grok-ba57f375`, `relxf-amend-grok-7d2de32b` | `01a24718-3f4a-7a41-a868-5e90087d335a`, `01a247b7-6dcc-7ef1-953c-f08d9f8ae3f4` |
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
   faults caught by its check. The support point's kernel fails its kit's extended check (ties of subnormal products
   under flush to zero): its hook is not installed.
2. **The installed hooks against the game's routines**: the crate's own callbacks (on the stand-in host, through
   `game_sites::Handler`), started from every state the kits' checks start the game's routine from (their case
   generators and probes, both float modes, both placements), against Unicorn running the game's routine from the
   user's dump; seeds 11 and 31, 20,000 cases a setting: 0 mismatches. Answered: every compared byte of memory (the
   routine's frame below the entry stack pointer aside), x19-x29, SP, the low halves of v8-v15 and the triangle's x0
   equal to the Arm's; every other register as given; FPSR as given, ORed with QC where the Arm raised it. Declined:
   nothing written, every register as given. A call the Arm faults on is never answered. A broken copy of each kernel
   (a corner, a word or a write wrong or dropped) shows mismatches through the same path.
3. **In the game**: not run yet (`HOS_NATIVE_PHYSICS=check`, below).

The checks are not in this repository: they need a dump of the game.

## Testing

1. `cargo test -p physics`: the hooks on the stand-in host (what each stores and hands back against its kernel on the
   same bytes, the declines and their reasons, an output in the game's image, the float-mode gate, `HOS_AB`,
   flush-to-zero, the body box's QC and its frame, the frames' alignment and reach, the support point's patched policy,
   the marks of what each call wrote, check mode's compare on every piece and the planted faults it must catch: a wrong
   byte, a dropped write, a lifted routine that differs or that finds its memory touched, a wrong x0, a missing QC; a
   call it could not copy left uncompared, one detailed line for two mismatches, a nested call's counts; another game
   build, the counts' lines, the interfaces' layout). Where a site is placed is
   checked by `cargo test -p sites` and `longshot-builder dev sites`.
2. A build, then the game with `HOS_NATIVE_PHYSICS=check` where bodies collide (the child Market: its crowd, the
   player against walls and the ground): every `MISMATCHES` count in the `physics` lines must be 0; the
   `physics declines` lines at the close say why calls ran lifted.
3. Speed: main against the change, and the change with `HOS_NATIVE_PHYSICS=0` against main; `HOS_AB=HOS_NATIVE_PHYSICS=0`
   flips it within one run. A piece measured slower than main's lift comes out (`game/crates/physics/README.md`, "One
   piece out").

## Open points

- A code mod that changes these routines away from the words the sites check is not seen at run time: the kernels
  would still answer for them (the crate's README says what an ExeFS patch meets). The support point's grouping
  policy is the exception: its hook runs the routine lifted when the host reports an ExeFS patch over those bytes, or
  cannot tell.
- Check mode runs each kernel on private copies of the memory it is given (`src/shadow.rs`), so the lifted routine
  always runs on memory as the call found it; a call whose regions cannot all be copied is not counted as compared.
- The support point is not installed (above); the relative placement's and the support point's kernels are to be
  replaced by single-pass runs.
- Not yet run in the game, measured, or built whole on Linux.
