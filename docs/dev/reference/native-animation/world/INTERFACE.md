# The world matrices kernel: the C interface

The candidate is one file, `anim_world.c`, implementing the one function of `anim_world.h` (this folder):

```c
int anim_world(const AnimWorldCall *call, AnimWorldOut *o, int *why);   /* SPEC.md section 2 */
```

Plain C (gnu11), x86-64, SSE / AVX intrinsics allowed (`<immintrin.h>`; SSE4.1, AVX2 and FMA behind the compiler's
own `__SSE4_1__`, `__AVX2__`, `__FMA__`), built with
`-std=gnu11 -O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror` for both `-march=x86-64-v3` and
`-march=x86-64`, and exact in both. No C++, no other source files, no build files, no `-ffast-math` (the file may
`#error` if `__FAST_MATH__` is defined). It may include `anim_world.h` and the standard C headers and intrinsics
headers; it needs no library function. Everything in it but `anim_world` is `static`.

## The call

`AnimWorldCall` carries the routine's arguments by meaning:

| Field | Meaning |
|---|---|
| `pose` | the guest address of the pose object (SPEC.md 1.1) |
| `first`, `end` | the first bone's index and one past the last, signed 32-bit (SPEC.md 2) |
| `fz` | 1 when the call runs with flush-to-zero on, else 0 |
| `range` | the resolver for what the routine reads |
| `store` | the resolver for what it writes |

`AnimWorldOut` is what a done call leaves:

| Field | Meaning |
|---|---|
| `written` | 1 when the call writes (`first < end`), else 0 |
| `at` | the guest address of the written block: the pose's world matrices' address + 64 × `first` (64-bit, wrapping) |
| `bytes` | its length: 64 × (`end` - `first`) |
| `data` | the block's bytes as the routine leaves them: world matrices `first` to `end - 1`, in order |

The caller stores `bytes` bytes of `data` at `at` when `written` is 1, and nothing else. The routine returns no value
and its other effects (scratch registers, condition flags) are dead at its return, so a kernel computes none of them.

## Rules

- **Reads.** `call->range(a, n)` gives the host pointer of guest bytes `[a, a + n)`, or NULL when they are not all
  mapped. Ask only for bytes the routine reads (SPEC.md 1 and 2: the pose object's three address words, the skeleton's
  bone-record address, the bone records' parent indices, the local records' flag words, scales, rows and translations
  as the cases use them, the parents' world matrices, and the block the call writes); asking reads nothing and may be
  repeated, in any order. No address has an alignment requirement. Guest memory is one flat mapping: within a range `range` returned, host and guest addresses
  differ by the same amount. A NULL for a range the routine would read: decline `ANIM_WORLD_RANGE`. A range whose end
  would pass 2^64 (wrap) is not mapped: decline `ANIM_WORLD_RANGE`.
- **Writes.** A kernel never writes guest memory, not even through a pointer `range` or `store` returned. It returns
  the bytes in `o->data`. Before answering, the block it reports must be accepted by `call->store(at, bytes)`
  (non-NULL); else decline `ANIM_WORLD_STORE`.
- **Size.** A call of more than `ANIM_WORLD_MAX` (256) bones is declined `ANIM_WORLD_SIZE`.
- **Float control.** `call->fz` is 1 when the call runs with flush-to-zero on, else 0. The caller calls the kernel
  only when the guest's float control is at its default (round to nearest, no default NaN, no traps, no half-precision
  modes) apart from flush-to-zero.
- **Float status: none.** Longshot's lift raises none of the Arm's cumulative status flags, so a kernel is told every
  one of them is set already and reports none: there is no status result, and the guest's status is left as it was.
  SPEC.md 0.4 lists which operations would raise which flag; none of them decides a result or a decline here.
- **The host's float environment.** The kernel is entered with the x86 MXCSR at round to nearest, flush-to-zero and
  denormals-are-zero off, all exceptions masked (status flags: anything). If it changes MXCSR it puts it back before
  returning.
- **Result.** Return 1 with `*o` filled and `*why = ANIM_WORLD_DONE`, or 0 with `*why` set to a reason below: then
  nothing is to be stored, and the caller runs the game's own code. A call with `first >= end` reads nothing and is
  done: return 1 with `written` = 0 (the caller then reads nothing else of `*o`).
- **Threads.** The game runs the routine on several worker threads: no writable globals shared between calls.

## Declines

| Reason | When |
|---|---|
| `ANIM_WORLD_RANGE` | a range the routine reads is not mapped (MUST decline); or `first` is negative (may decline; if answered, every index is sign-extended to 64 bits as SPEC.md 1.1 says) |
| `ANIM_WORLD_STORE` | `store` refuses the written block (MUST decline) |
| `ANIM_WORLD_ALIAS` | the written block overlaps one of the fields SPEC.md 2.7 lists (MUST decline) |
| `ANIM_WORLD_SIZE` | more than `ANIM_WORLD_MAX` bones (MUST decline) |
| `ANIM_WORLD_VALUE` | a value the kernel does not compute itself (may decline): see below |
| `ANIM_WORLD_NARROW` | under `fz` = 1, an operation the call performs has an exact value in the flush boundary class of SPEC.md 0.5, where the Arm and Longshot's lift store different values (MUST decline, so that the kernel and the translated code agree) |
| `ANIM_WORLD_NAN` | an operation the call performs (a product, fused step, sum or quotient of SPEC.md section 2) gives a NaN: main's lift (since #2235, `LONGSHOT_FP_NATIVE`) gives x86's NaN bits there, not the Arm's of SPEC.md 0.3 (MUST decline, added 2026-12-07; a NaN only copied, SPEC.md 2.3's `P3` and 2.4, is not one) |
| `ANIM_WORLD_NOFMA` | the build has no fused multiply-add instruction (`__FMA__` undefined) and the kernel does not compute the fused operation another exact way (may decline) |

The MUST rows are calls whose result the kernel cannot give: answering one is a failure. The "may" rows are the
kernel's choice. A declined call costs speed, not correctness, but the x86-64-v3 build must answer every call with
`first >= 0` that meets none of the MUST conditions and in which every operation of SPEC.md section 2 the call
performs (a product, fused step, sum or quotient; a copy is not an operation, and lane w of `T'` is not computed) has
operands that are zeros or normal floats and a rounded result that is either a finite float of magnitude strictly
above 2^-126 or a zero whose exact value is zero (a product with a zero factor, terms that cancel exactly). A result
whose exact value is nonzero with a magnitude below 2^-126 (whatever it rounds to), or whose rounded magnitude is
exactly 2^-126, may be declined; under `fz` = 1 one in SPEC.md 0.5's class must be (`ANIM_WORLD_NARROW`; another
reason is fine when the kernel stops on an earlier problem). Values that are only copied (SPEC.md 2.3's `P3`, 2.4) are stored bit for bit, NaNs and
subnormals included, and are never a reason to decline. The check calls the cases it draws in this class plain and
fails a run that declines one. Answering more (NaNs, infinities, subnormals, flush-to-zero cases, a negative `first`,
the plain x86-64 build) is welcome where it stays exact.
