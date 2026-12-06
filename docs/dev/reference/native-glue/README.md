# Native physics glue

`HOS_NATIVE_GLUE` controls the box transform and primary matrix-to-quaternion entry.
The [geometry kit](leaves/SPEC.md) also specifies the point transform and the second quaternion entry,
which remain available for offline tests. The two quaternion entry points share one kernel.

## Provenance

Grok session `01a24852-2833-7471-acf7-be5f185fc29f` wrote the current leaves kernel in a fresh clean-room run.
It received the geometry kit and pass/fail feedback under the [implementer's brief](leaves/BRIEF.md).
An independent exactness gate passed all four configurations. The port wires the kernel through the ABI
of the pinned build. That gate runs against the game's routine in an Arm emulator and stays outside this
repository; `tests/test_glue_kernels.py` holds what can be checked without the game: the interface on
random calls (every in-class call done, a declined call writing nothing) and the same bytes from the
kernel built for this CPU, x86-64-v2, baseline x86-64 and at `-O0`.

The December exactness gate covered the FZ boundary where the lift rounds a result to a normal value and the
guest CPU flushes it to zero. The kernel declines that case.

A separate Opus session wrote the [damping kit](damping/SPEC.md). Grok session
`01a248b6-793a-7160-8b49-d1a97b408327` wrote the current kernel from the amended kit and pass/fail feedback.
The fresh clean-room kernel replaces the amendment-pass source through the same
[interface](damping/INTERFACE.md). An independent exactness gate passed all 16 configurations.

## What the hooks preserve

Each geometry hook replaces a whole function. Its one destination is the complete result, 16 bytes for
the quaternion entry and 32 for the box. These are void routines with no guest stack frame or
stack residue. The native path leaves the registers and FPSR as given. The hook passes FZ from FPCR and the
lift's cumulative-status policy is explained in the [interface](leaves/INTERFACE.md).

Check mode snapshots the destination specified by the call, predicts the kernel's answer in scratch, and
compares the bytes and caller-visible registers after the lift runs. An empty box can read its bounds between
stores. When its input and output overlap, the scratch preserves that overlap. The lift's result remains in the game.

The pinned image has 20 direct box call sites, 34 at the primary quaternion entry and 15 at its copy, and
49 point call sites. The callers use the output buffers and their own preserved state. The number of dynamic
calls depends on the scene. Each entry can be timed independently.

## Cloth damping

Damping is off and has no site rows. The stack-residue probe reached `f_804e3b00`, which
copies a struct with one unwritten padding byte into its result. The probe used a hypothesized caller chain.
Whether that copy can reach the skipped power calls' spill bytes at the same depth during play remains unresolved.
The damping kernel and hooks stay buildable for offline tests while the lift runs the loop.

The game runs the two power calls for the first weighted particle of each run. The damping hook takes their
results and processes a prefix whose power arguments repeat. The translated step advances the four record
pointers and the particle count when the hook hands back control. A changed power argument returns the next
particle to the lift, including its power calls. The kernel declines at the FZ rounding boundary or stops the
prefix before a later particle reaches it.

The offline tests drive the check-mode observers directly. The loop step checks the predicted continuation
registers, and the loop exit compares every byte of the predicted velocity records, the frame and the state
the epilogue still uses. The offline callback proof executed the jump and verified
the actual hand-back used by the continuation. An in-game check passes when both mismatch and unpaired
prediction counts are zero.

For a future wiring trial, measure damping from outside the whole function, since a single loop can reach
the hook again. Compare `HOS_NATIVE_GLUE=0` against pinned main to account for the cost of the trial's
dormant sites.

The skipped power calls use scratch below the damping frame. The next power call initializes its own spills
before reading them. The loop reads its current frame and the caller resumes in its own frame. The kernel
declines when an array or its settings span overlaps the damping frame or the reserved scratch below it.

## ExeFS patches

The builder protects sites, jump targets, guards, and signatures. A patch elsewhere in a replaced routine
can apply, and a native leaf may bypass the patched instructions on an answered call.
`HOS_NATIVE_GLUE=0` runs the translated code for every call.
