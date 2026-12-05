# Native physics glue

`HOS_NATIVE_GLUE` controls the box transform, matrix-to-quaternion conversion, point transform and cloth damping
loop. The [geometry kit](leaves/SPEC.md) specifies the three leaves. The two quaternion entry points share one kernel.

## Provenance

The November geometry kit and its C implementation came from separate sessions. The kit writer described the
routines and their floating-point behavior. The implementer worked from the [brief](leaves/BRIEF.md) using the
specification, interface and pass/fail feedback. The December exactness gate covered the FZ boundary where
the lift rounds a result to a normal value and the guest CPU flushes it to zero. The kernel declines that case.
The November notes and December ledger identify the kit and result by piece. Both records leave the original
session IDs unspecified.

The C in [the glue crate](../../../../game/crates/glue/) is the spec-written result. The port takes only ABI
information from November's closed prototype.

The [damping kit](damping/SPEC.md) was written by a separate Opus session. The Grok implementation session
was `01a2472d-2358-70c0-b395-f33913f44397`. The current kernel is the gated FZ amendment from
`01a247cb-830a-7233-b297-af0389c9701d`, which worked from that implementation and the amended kit. A fresh
implementation from the kit is intended to replace it through the same [interface](damping/INTERFACE.md).

## What the hooks preserve

Each geometry hook replaces a whole function. Its one destination is the complete result, three entries
writing 16 bytes each and the box entry writing 32. These are void routines with no guest stack frame or
stack residue. The native path leaves the registers and FPSR as given. The hook passes FZ from FPCR and the
lift's cumulative-status policy is explained in the [interface](leaves/INTERFACE.md).

Check mode snapshots the destination specified by the call, predicts the kernel's answer in scratch, and
compares the bytes and caller-visible registers after the lift runs. An empty box can read its bounds between
stores. When its input and output overlap, the scratch preserves that overlap. The lift's result remains in the game.

The pinned image has 20 direct box call sites, 34 at the primary quaternion entry and 15 at its copy, and
49 point call sites. The callers use the output buffers and their own preserved state. The number of dynamic
calls depends on the scene. A fixed hook cost matters most for the two short vector routines, especially the
point transform, so each piece has its own install group and can be timed or removed independently.

## Cloth damping

The game runs the two power calls for the first weighted particle of each run. The damping hook takes their
results and processes a prefix whose power arguments repeat. The translated step advances the four record
pointers and the particle count when the hook hands back control. A changed power argument returns the next
particle to the lift, including its power calls. The kernel declines at the FZ rounding boundary or stops the
prefix before a later particle reaches it.

The loop step checks the continuation registers in check mode. The loop exit compares every byte of the
predicted velocity records, the frame and the state the epilogue still uses. Both observers are installed only
in check mode. A prediction that never reaches its observers remains visible in the shutdown counts.
Measure damping from outside the whole function, since a single loop can reach the hook again.

The skipped power calls use scratch below the damping frame. The next power call initializes its own spills
before reading them. The loop reads its current frame and the caller resumes in its own frame. The kernel
declines when an array or its settings span overlaps the damping frame or the reserved scratch below it.
