# The effect resource's set-up arrays: the C interface

The candidate is one file, `vfx_create.c`, implementing the two functions of `vfx_create.h` (this folder):

```c
int vfx_create_index(const CreateIndexCall *call, int *why);      /* SPEC.md section 2 */
int vfx_create_entries(const CreateEntriesCall *call, int *why);  /* SPEC.md section 3 */
```

Plain C (gnu11), x86-64, built with `-std=gnu11 -O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror` for
both `-march=x86-64-v3` and `-march=x86-64`, and exact in both. SSE2 intrinsics always; SSE4.1 and AVX2 behind the
compiler's own `__SSE4_1__` / `__AVX2__`. No C++, no other source files, no build files. It may include
`vfx_create.h`, the standard C headers and the intrinsics headers.

## What a call answers

Each function answers one call of its routine **from the point where the routine's table has been allocated and
cleared** to the end of the routine's own work on it (SPEC.md 2 and 3), or declines it whole. The allocation, the
allocator's bookkeeping, the clearing before the call and the release after it stay the game's code; a kernel never
calls anything of the game's.

| `CreateIndexCall` | Meaning (SPEC.md 2) |
|---|---|
| `header` | `H`, the placement array header (its first 8 bytes hold the index array's address) |
| `list` | `L`, the item list |
| `table` | `T`, the scratch table: `count` records of 48 bytes, all zero |
| `count` | `n`, signed: the item count both arrays were sized for |
| `range`, `store` | the resolvers below |

| `CreateEntriesCall` | Meaning (SPEC.md 3) |
|---|---|
| `owner` | `O`, the entry owner (its table's address, capacity and counts at the offsets of SPEC.md 3) |
| `list` | `L`, the item list |
| `range`, `store` | the resolvers below |

## Common rules

- **Reads.** `call->range(a, n)` gives the host pointer of guest bytes `[a, a + n)`, or NULL when they are not all
  mapped. Read guest memory only through pointers it returned. Ask only for ranges the routine reads on the path the
  call takes (SPEC.md 4 lists them); asking reads nothing and may be repeated. Guest memory is one flat mapping:
  within a range a resolver returned, host and guest addresses differ by the same amount. Keep every address and
  length at full 64-bit width (the game's memory lies above 4 GB, up to 2^39).
- **Writes.** A kernel writes guest memory itself, through pointers `call->store(a, n)` returned (non-NULL: all
  mapped, no byte in the game image), and only once it knows it will answer: **a declined call writes no guest
  byte**. Validate everything first (every range, every alias test, every count), then write.
- **No guest code.** Nothing a kernel does may depend on code of the game's; there is none to call.
- **Float control and status.** Neither routine does float arithmetic: no float control setting changes a result, and
  no cumulative status flag (IOC, DZC, OFC, UFC, IXC, IDC) can rise. As for every Longshot kernel, the guest's status
  is not an input or a result: Longshot's lift raises none of those flags, a kernel is told they are all set already,
  and reports none.
- **The host's float environment.** A kernel is entered with the x86 MXCSR at its default; it leaves it as it found
  it.
- **Result.** Return 1 with every write of SPEC.md 2.4 or 3.2 made and `*why = CREATE_DONE`, or 0 with `*why` set to
  a reason below and nothing written. Declines cost speed, not correctness, but a kernel that declines plain calls
  does not do its job: the check fails when a plain call is declined (HARNESS.md).
- **Threads.** The game may build resources on several threads: no writable globals shared between calls
  (`_Thread_local` scratch is fine).

| Reason | When (SPEC.md 4) |
|---|---|
| `CREATE_RANGE` | a range the routine reads is not mapped |
| `CREATE_STORE` | a range the routine writes is refused by `store` |
| `CREATE_ALIAS` | bytes the routine writes overlap bytes it reads, or two written ranges overlap |
| `CREATE_SHAPE` | a list or count outside what SPEC.md 4 requires a kernel to answer |

## What the caller does with the result

Answered: the caller continues the routine after its kernel's part (the release of the scratch table and the return
of 1 for the placement index; the ready mark and the return of 1 for the entry table). Declined: the game's own code
runs the part from the same state. Nothing else of the routine's state is handed back: the routines keep no value in
a register that the rest of the routine or its callers read (the porter's notes, not given to the implementer, show
where).
