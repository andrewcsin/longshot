# Particle emitter update bookkeeping

The clock pass advances elapsed time and clears the emitter's accumulated module mask. The live-list pass clears the previous list and rebuilds an inclusive range of particle indices from a circular time table. These are separate invocations. The game can run modules and change any of the inputs between them. Each invocation uses the inputs as they stand when it begins.

## Data

All fields are little-endian and may be unaligned. Addresses are unsigned 64-bit guest addresses. A clock, birth time, age or time step is IEEE binary32. The emitter fields used by the two passes are:

| Offset | Type | Meaning |
|---|---|---|
| 0x20 | unsigned 32-bit | Emitter mode |
| 0x28 | unsigned 64-bit | Accumulated module mask |
| 0x7c | signed 32-bit | Particle ring capacity |
| 0xc8 | signed 32-bit | Last ring index, inclusive |
| 0xcc | signed 32-bit | First ring index |
| 0xd0 | signed 32-bit | Number of published list entries |
| 0xdc | binary32 | Secondary elapsed time |
| 0xe4 | binary32 | Primary elapsed time |
| 0xe8 | binary32 | Current particle time used to evaluate births |
| 0x2c8 | address | Start of the published list |
| 0x2d0 | signed 32-bit | Number of old list slots to clear |
| 0x970 | address | Start of the particle time table |

Each time row occupies eight bytes. Its first four bytes hold the birth time and the next four hold a signed 32-bit integer lifetime. Each published list slot occupies sixteen bytes. Its first four bytes hold a ring index. Clearing a slot clears all sixteen bytes.

## Clock pass

Clear all eight bytes of the module mask. The new primary elapsed time is the sum of the frame step and the old primary elapsed time, in that operand order. When the mode is exactly two, the new secondary elapsed time is the sum of the same frame step and the old secondary elapsed time, also in that order. For every other mode the secondary elapsed time retains its bits. Each sum rounds independently to binary32. The particle time at offset 0xe8 is a separate clock.

## Live-list pass

Clear the first `clear_count` list slots and set the published count to zero. A zero clear count touches no list bytes at this point. The clear count, the ring capacity and the eventual published count can all differ.

The scan is enabled when bit zero of the call's update flags is set and the first index is nonnegative. The remaining flag bits have no effect. With the scan disabled the first index retains its entry value and the clear and count reset are the entire result.

With the scan enabled, consider the circular interval from the first index through the last, including both. The successor of the largest index in the ring is zero. Equal endpoints represent a single row. Find the earliest live row in this order. A row is live if all three comparisons below are true:

1. Its birth time is greater than or equal to zero.
2. Its age, the binary32 difference of the current particle time minus the birth time, is greater than or equal to zero.
3. Its age is **strictly less** than the binary32 conversion of its signed integer lifetime.

Use ordered comparisons. Either sign of zero compares equal to zero. An unordered comparison is false. Round the age and the integer conversion separately before comparing them. At a nonnegative birth, the conversion can raise inexact even when the age fails its lower bound.

If no row is live, the new first index is the last index and the published count remains zero. Otherwise the new first index is the earliest live index. Publish **every** index in the circular interval from that index through the last, including intervening expired or unused rows. After the first live row no later time value affects the answer. In particular, a live row before the last includes the last even when the last row itself has expired.

For example, take a five-row ring from index three through index one. If three is expired and four is live, publish the index words four, zero and one. The new first index is four and the count is three.

Write one index word to the beginning of each successive list slot, starting at list slot zero. The published count is the number written. The other twelve bytes of each slot keep the result of the initial clear or, beyond the cleared prefix, their entry bytes. For a nonempty output of length `count`, the last written word ends at list byte offset `16 * (count - 1) + 4`, exclusive. The capacity, last index and clear count retain their values. On an active scan the time table is read-only.

## Binary32 rules

The rounding direction is nearest with ties to even. Convert the signed lifetime directly from its integer value. Addition and subtraction each round once. A magnitude beyond the round-to-nearest overflow boundary yields signed infinity. Exact cancellation gives positive zero, except that adding two negative zeros gives negative zero. Subtraction follows the same signed-zero rule as adding the negation of the second finite operand.

With flush-to-zero enabled, replace a subnormal arithmetic or comparison operand by zero of its sign before the operation. A nonzero arithmetic result of magnitude below the smallest positive normal becomes zero of its sign. With flushing disabled retain gradual underflow. Raw words in untouched fields retain their bits in both modes.

For arithmetic with NaN operands, choose the first signalling NaN in operand order if present, otherwise the first quiet NaN. Preserve the chosen sign and payload and set its quiet bit. Without a NaN operand, opposite infinities in a sum or equal infinities in a difference produce the positive default quiet NaN, bit pattern `0x7fc00000`. Finite arithmetic with one infinite operand follows IEEE rules.

On Arm an arithmetic operation with a signalling NaN or an invalid infinity combination can raise invalid. A quiet comparison can raise invalid for a signalling NaN. Flushing a subnormal input can raise input-denormal. Flushing a tiny nonzero result can raise underflow. Overflow can raise overflow and inexact. Rounding an unrepresentable arithmetic result or integer conversion can raise inexact. Neither pass divides. Longshot treats every cumulative flag as already set for the kernel and accepts no status update. No decline depends on raising one of these flags.

## Represented inputs

For an active scan the supported ring has both indices in the interval from zero through capacity minus one. A negative clear count or an active scan outside this domain is declined. A disabled scan ignores the capacity, last index and time-table address. On an active scan, the table, the emitter and the used list span must satisfy the separation and mapping rules in INTERFACE.md. These rules allow the kernel to inspect time rows before making any change. A declined pass leaves the complete invocation to the translated routine.
