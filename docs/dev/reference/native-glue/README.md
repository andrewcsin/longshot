# Native physics glue

`HOS_NATIVE_GLUE` controls the box transform, matrix-to-quaternion conversion and point transform. The
[geometry kit](leaves/SPEC.md) specifies their results. The two quaternion entry points share one kernel.

## Provenance

The November geometry kit and its C implementation came from separate sessions. The kit writer described the
routines and their floating-point behavior. The implementer worked from the [brief](leaves/BRIEF.md) using the
specification, interface and pass/fail feedback. The December exactness gate covered the FZ boundary where
the lift rounds a result to a normal value and the guest CPU flushes it to zero. The kernel declines that case.
The November notes and December ledger identify the kit and result by piece. Both records leave the original
session IDs unspecified.

The C in [the glue crate](../../../../game/crates/glue/) is the spec-written result. The port takes only ABI
information from November's closed prototype.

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
