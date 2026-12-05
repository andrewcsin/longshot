# The contact set-up kernel: the C interface

The candidate is one file, `physics_contact.c`, implementing the one function of `physics_contact.h` (this folder):

```c
int physics_contact(const ContactCall *call, ContactOut *o, int *why);   /* SPEC.md */
```

Plain C (gnu11), x86-64, SSE2 intrinsics allowed (SSE4.1 / AVX2 behind the compiler's own `__SSE4_1__` / `__AVX2__`),
built with `-std=gnu11 -O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror` for both `-march=x86-64-v3`
and `-march=x86-64`, and exact in both. No C++, no other source files, no build files. It may include
`physics_contact.h` and the standard C headers and intrinsics headers.

## The call

`ContactCall` carries the routine's arguments by meaning (SPEC.md 1.1 names them):

| Field | Meaning |
|---|---|
| `step` | the solver step's constants `S` |
| `manifold` | the contact manifold `M` |
| `pair` | the body pair `P` |
| `masses` | the masses block `T` (its word at `+0x20` is the cache's address `J`) |
| `body_a`, `body_b` | each body's pointer pair: 8 bytes, the body's address; 8 bytes, its motion's address |
| `out` | the solver record the call builds |
| `stack` | the stack address at entry; the routine's own frame is the `0x1e0` bytes below it (SPEC.md 1.4) |
| `one_body` | 1 when only body A moves, else 0 |
| `solver_bits` | two bits for the record's byte 6 (0 to 3) |
| `impulse_sum` | the float `s` of SPEC.md 6.6, as its binary32 bits |
| `record_flag`, `extras`, `friction`, `flag_12` | four bytes (0 to 255), the stack arguments' values |
| `block_size` | a 32-bit word, the stack argument's value (the kernel does not read the stack for these) |
| `fz` | 1 when the call runs with flush-to-zero on, else 0 (with SPEC.md 1.3 it changes no bit) |
| `range`, `store` | the resolvers below |

All addresses are 64-bit guest addresses: the game's data lies above 4 GB (its heap from 64 GB, its stacks just below
`2^39`); never truncate one to 32 bits.

## Common rules

- **Reads.** `call->range(a, n)` gives the host pointer of guest bytes `[a, a + n)`, or NULL when they are not all
  mapped. Ask for every range before reading it (SPEC.md 1.2 lists what may be read; reading whole spans is
  allowed); asking reads nothing and may be repeated. NULL: decline `CONTACT_RANGE`. Guest memory is one flat mapping:
  within a range `range` returned, host and guest addresses differ by the same amount. Never touch guest memory
  through any other pointer: the check maps some of the case's memory nowhere and fails a call that touches it.
- **Writes.** A kernel never writes guest memory. It returns the stores in `ContactOut`, and the caller makes them
  (or, in Longshot's check mode, compares them with what the game's code wrote). Every store must be accepted by
  `call->store(a, n)` (non-NULL: mapped, no byte in the game image); else decline `CONTACT_STORE`.
- **Float control.** The caller calls the kernel only when the guest's float control is at its default (round to
  nearest, no default NaN, no traps) apart from flush-to-zero, which `fz` gives.
- **Float status: none.** Longshot's lift raises none of the Arm's cumulative status flags (IOC, DZC, OFC, UFC, IXC,
  IDC), so the kernel is told every one of them is set already and reports none: there is no status result, and the
  guest's status is left as it was. (The routine's flags would be: Inexact almost everywhere, Divide-by-zero in the
  masked divisions of SPEC.md 3, 6.2 and 6.5 when a divisor is zero, Invalid in a masked `0 / 0` and in a saturating
  conversion. None decides a decline; SPEC.md 1.3 decides on values.)
- **The host's float environment.** The kernel is entered with the x86 MXCSR at round to nearest, flush-to-zero and
  denormals-are-zero off, all exceptions masked (status flags: anything). If it changes MXCSR it puts it back before
  returning.
- **Threads.** The game runs the routine on several worker threads: no writable globals shared between calls.

## The result

Return **1** with `*why = CONTACT_DONE` and `*o` filled when the call is done:

- `o->nstores` stores (at most `CONTACT_MAX_STORES`), each `{at, len, off}`: `len` bytes from `o->bytes[off]` to guest
  address `at` (`off + len` at most `CONTACT_STORE_BYTES`, `len` at least 1).
- Together the stores cover **exactly** the bytes the routine writes (SPEC.md 9: the record without its unwritten
  bytes, the cache rows, the byte `REF+0x2c` when written), each byte once, with the routine's final bytes. Their
  order does not matter (the written ranges never overlap: SPEC.md 1.4).

Nothing else: the routine returns no value, and its other effects (its frame below `stack`, scratch registers,
condition flags) are dead when it returns, so a kernel computes none of them.

Return **0** with `*why` set to a reason when the call is declined: then nothing is stored, and the caller runs the
game's own code. Declines cost speed, not correctness, but a kernel that declines ordinary calls does not do its job
(HARNESS.md gives the share the reference answers).

| Reason | When (SPEC.md) |
|---|---|
| `CONTACT_RANGE` | a range the call reads is not mapped (1.2) |
| `CONTACT_STORE` | a range the call writes is not mapped, or lies (in part) in the game image (1.2) |
| `CONTACT_ALIAS` | a written range overlaps another written range, a range read, or the routine's frame (1.4) |
| `CONTACT_COUNT` | the point count `n` is not 1 to 4 (1.5) |
| `CONTACT_MODIFIER` | the world's contact modifiers apply to the pair (1.5) |
| `CONTACT_VALUE` | a value outside the class of 1.3 (an operand not in class, a NaN or subnormal compared, a NaN or subnormal body offset) |

When several reasons apply to one call, the kernel may return any one of them. These declines are required where
SPEC.md says so (otherwise the bits can differ); a kernel may decline any other
call it cannot prove, at the cost of speed.
