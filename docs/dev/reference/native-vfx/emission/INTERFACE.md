# Native interface for the emission step

Implement `int vfx_emission(const EmissionCall *call, EmissionResult *result, int *reason)` from `vfx_emission.h` in a single C11 file. One call handles one pass. The caller owns the input, result storage, guest memory and publication. The return is 1 with reason `EMISSION_DONE` on success, or 0 with a decline reason. Each invocation stands alone, even when several passes belong to one emitter. The only writable guest spans are listed below.

## Inputs and results

Floats in the structures are raw 32-bit words. Integer and pointer fields are unsigned. The `emitted` result of count holds the bit pattern of a signed integer. Submission and rescheduling receive a positive count as an unsigned argument in their normal calling environment. All guest addresses are 64-bit byte addresses. Form offsets using unsigned 64-bit addition. Validate whole contiguous ranges, retaining the high bits. Loads may be unaligned. Read multibyte values in little-endian order.

| Pass | Input fields of EmissionCall | Fields to fill in EmissionResult |
|---|---|---|
| EMISSION_COUNT | module, end_mode, step, clock, start, end, carry, rate, rate_multiplier, sample | mark_started (exactly 0 or 1), increment, carry, credit, emitted |
| EMISSION_PACKET | frame, context, angle and translation triples, numeric_addresses | context_prefix, basis, rows, translation (all four words) |
| EMISSION_RESCHEDULE | module, context, interval_base, sample, emitted, end_mode, step, clock, end, carry | interval, credit, time |
| EMISSION_ADVANCE | module, end_mode, step, clock, end, carry | time |

Every pass also receives `pass`, `fz` (0 or 1), `read` and `writable`. Packet's positive particle count belongs to the caller and passes directly to submission. Count's initial increment is positive zero. Count's sample is the already obtained sample, or positive zero when no draw was required. The host uses the carry and current inputs as provided, without fetching an older copy or repeating a random draw.

For packet the caller supplies a read-only **host** array of six 64-bit guest addresses in `numeric_addresses`. The `EmissionNumericField` constants index this array. Use the resulting guest addresses with the ordinary range callbacks. The remaining passes do not require this array.

## Guest access and eligibility

`read(address, bytes)` returns a stable host pointer to a span, or null on refusal. Its storage is read-only. `writable(address, bytes)` returns nonzero when the caller can publish the entire span. Granting one operation promises nothing about another span, access kind or pass. The caller supplies stable ordinary memory for an invocation. Use no direct conversion from a guest address to a host pointer. Prepare results privately until every required check succeeds. A decline must leave the guest, input, result storage and host floating-point environment unchanged. Only the reason is supplied on a decline.

Use `EMISSION_RANGE` on a refused required read, `EMISSION_STORE` on a refused required write, `EMISSION_ALIAS` for the overlaps below and `EMISSION_LIMIT` for count's period ceiling. Endpoints below are byte offsets. Brackets closed on the left and open on the right describe a span. Within each pass the paragraphs give validation priority for simultaneous failures.

- **Count.** Obtain module `[0x58,0x69)`. Require write access to `[0x60,0x64)` and, only on a first frame, `[0x68,0x69)`. Next convert the period count. Decline when the signed count is greater than `EMISSION_MAX_PERIODS` (4096). Signed values at or below the ceiling proceed to the numerical check. The caller writes the byte one if mark_started is set and publishes the credit word.
- **Packet.** Read frame `[0,112)`, context `[0,44)`, and both eight-byte coefficient pointer cells. Define the destination as frame + 112. Require writes to destination `[0,44)` and `[48,176)`. The full 176-byte destination must be disjoint from the context prefix and both coefficient pointer cells. In the following order, require disjointness from each source and obtain its readable span: the two pointed-to five-float arrays (sine first), FIRST_PAIR and SECOND_PAIR (8 bytes each), SECOND_SIGNS and THIRD_SIGNS (16 bytes each). Take each numeric field address from the corresponding entry in `numeric_addresses`. Source spans may overlap one another. All these checks precede publication. The caller writes exactly the ranges in the packet layout and supplies its count and pointers to submission.
- **Reschedule.** Require a writable time word at module `[0x64,0x68)`. Read module `[0x54,0x64)` and the eight-byte pointer at context + 8. If module `[0x5c,0x60)` overlaps any byte of this pointer, decline for alias before following it. Obtain the four-byte interval scale at set + `0x398`. If this scale overlaps the same provisional word, decline for alias. Finally require the eight-byte write at module `[0x5c,0x64)`. On success the caller publishes interval, credit and time. These grants permit the ordered calculation in SPEC.md to publish its final values once.
- **Advance.** Require a writable time word at module `[0x64,0x68)`. The caller publishes the one time result. All its numeric inputs are in the call structure.

The porter resumes translated work at the same pass on a decline. A refused quiet advance can execute independently of the earlier count. A completed reschedule includes its own time advance. After the pass-specific applicability checks, return EMISSION_FZ_ROUNDUP under FZ when an executed product, fused step or quotient in count, packet or reschedule has exact magnitude in [2^-126 - 2^-150, 2^-126). No result or guest byte is published. A conservative guard may also decline an FZ calculation when one of these operations has a nonzero operand or rounded result of magnitude at most 2^-63. Every other eligible call must answer, including exceptional values and either incoming saturation state. Advance has no numerical decline.

## Floating-point environment

The caller guarantees nearest-even rounding, default-NaN mode off, exceptions masked and ordinary binary32 arithmetic with guest input/output flushing controlled by `fz`. Treat all cumulative arithmetic exception bits as set for eligibility and report no cumulative flags. The saturation bit always retains its exact incoming value. No field is needed for any of these flags. The caller preserves the guest's complete status and control.

Host SSE starts in nearest-even mode with masked exceptions, gradual underflow and arbitrary incoming sticky exception bits. Preserve the whole host control and status word on both returns. Compile with contraction disabled. Defining `EMISSION_FLOAT_HELPERS` before including the public header enables optional inline binary32 helpers for ordered arithmetic, rounding, comparisons and NaNs. They implement guest flushing in software. The mathematical definitions in SPEC.md also cover division and the two other integral rounding modes.
