# Bone records to matrices: the C interface

The candidate is ONE file, `anim_bones.c`, implementing the one function of `anim_bones.h` (this folder):

```c
int anim_bone_matrices(const AnimBonesCall *call, AnimBonesResult *res, int *why);
```

It answers one whole call of the game's routine (entry `0x814f9460`, map row `animation-bone-matrices`) or declines it
whole. Plain C (`-std=gnu11`), x86-64, SSE intrinsics allowed (SSE4.1, AVX2 and FMA behind the compiler's own
`__SSE4_1__`, `__AVX2__`, `__FMA__`). The file is built on its own with

    clang -std=gnu11 -O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror -march=<m> -c anim_bones.c

for `-march=x86-64-v3` (AVX2 and FMA: the build that counts) and `-march=x86-64` (SSE2 only), and must be exact in
both, without a warning in either. No C++, no other source files, no build files, no `-ffast-math`-style shortcuts, no
`long double`. It may include `anim_bones.h` and the standard C and intrinsics headers. A build without `__FMA__` may
decline every two-row call (reason `build`) or compute the fused steps exactly by other means; it must never answer
with a product rounded before the subtraction.

## The call

`AnimBonesCall`, by meaning:

| Field | Meaning |
|---|---|
| `pose` | guest address of the pose header (SPEC.md 1.1) |
| `out` | guest address of output record 0 (SPEC.md 1.3; record `i` at `out + 96 i`) |
| `fz` | 1 when the call runs with flush-to-zero on, else 0 |
| `range` | `range(addr, n)`: a read-only host pointer to guest bytes `[addr, addr + n)`, or NULL when they are not all mapped |
| `store` | `store(addr, n)`: 1 when guest bytes `[addr, addr + n)` may be stored (all mapped, none in the game image), else 0 |
| `scratch`, `room` | a host buffer of `room` bytes for the new output bytes (the caller gives at least 96 x 256) |

The caller calls the kernel only when the guest's float control is at its default (round to nearest, default NaN
off, no traps or other mode bits) apart from flush-to-zero, which it passes in `fz`.

**Memory.** All guest memory is read through `range`, never written. Ask before reading (asking reads nothing; it may
be repeated; it is cheap but not free, so ask for whole arrays once). The routine reads the header's first 13 bytes
`[pose, pose + 13)`, and when `count` is nonzero the input records `[records, records + 80 count)` and the output
records `[out, out + 96 count)` (their old bytes); ask within those. Guest memory is one flat mapping: within a range
that `range` returned, host and guest addresses differ by the same amount. Guest addresses are 64-bit (the game's data
lie at 64 GiB and up to 2^39): never narrow one.

## The result

Return **1**, `*why = ANIM_BONES_DONE`, when the call is done:
- `res->at = out`, `res->bytes = 96 x count`, and `scratch[0, 96 count)` holds the new bytes of all `count` output
  records: for each record its old bytes (read through `range`) with the routine's writes applied (SPEC.md sections 2
  to 4; a skipped record, and the bytes a record never writes, keep their old bytes). The caller copies them to
  `out`, and in check mode compares them with what the game's routine wrote.
- `count = 0`: `res->bytes = 0` (nothing to store; `out` is then not read and may be anything).

Return **0** when the call is declined, `*why` set to one of the reasons below: nothing to store, nothing changed (the
kernel never writes guest memory); the caller then runs the game's routine on the unchanged state.

There is no exit register state: the routine returns no value, and no caller reads a scratch register or the condition
flags after it (PORT.md), so the kernel reports nothing but the bytes.

## Declines

| Reason | When the kernel may decline |
|---|---|
| `ANIM_BONES_RANGE` | `range` returned NULL for a range the routine reads (the header, the input records, the output records) |
| `ANIM_BONES_STORE` | `store(out, 96 count)` returned 0 |
| `ANIM_BONES_ALIAS` | the output records `[out, out + 96 count)` overlap the header `[pose, pose + 13)` or the input records `[records, records + 80 count)` (two ranges `[p, p + pn)` and `[q, q + qn)` overlap when `p < q + qn` and `q < p + pn`, in unsigned 64-bit arithmetic) |
| `ANIM_BONES_ROOM` | `96 x count > room` |
| `ANIM_BONES_VALUE` | a computed record has a value outside the class of SPEC.md section 5 (a NaN; with `fz`, a nonzero magnitude below `2^-125`) |
| `ANIM_BONES_BUILD` | a two-row call in a build without `__FMA__` |

Every other call must be answered: in particular a call whose records all lie in mapped memory apart from one
another, with ordinary values (unit-length rows and quaternions, blends of them, rows that are zero or parallel, exact
zeros of either sign), whatever its skipped records hold (any bits, NaNs included: a skipped record is never computed,
and its weight never causes a decline). A kernel that declines ordinary calls does not do its job; the check fails
it (HARNESS.md).

## The host's float environment and threads

The kernel is entered with the x86 MXCSR at round to nearest, flush-to-zero and denormals-are-zero off, all exceptions
masked (status flags: anything). If it changes MXCSR it puts it back before returning. It reports no float status: the
guest's status is left as it was (SPEC.md section 6).

The game runs this routine on several worker threads: the kernel is reentrant (no writable globals shared between
calls).
