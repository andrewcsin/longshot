# The effect resource's set-up arrays: behavioural spec of two kernels

When an effect's resource is set up (an area loads, an effect first spawns), the particle system builds small
lookup arrays from lists of items, each item carrying a 64-bit key: it keeps each distinct non-zero key once, sorts
the kept keys from largest to smallest, and, for one of the two arrays, records for each kept key the position of the
first item that carries it. Two routines do this, in the same unit:

- the **placement index** (section 2): fills a scratch table with the distinct keys, sorts it, then writes a 16-bit
  index array, one position per kept key;
- the **entry table** (section 3): fills an owner object's entry table with the distinct keys, continuing a count
  the owner already holds, and sorts it.

Both routines first ask an allocator for their arrays, record the allocation and clear the table; that part stays the
game's code. A kernel answers what follows, **from the moment the table has been cleared**: the collection, the sort,
the index (section 2 only), and the owner's bookkeeping (section 3 only). `INTERFACE.md` gives the C interface;
`HARNESS.md` says how a candidate is checked against the game's own routines.

There is no float arithmetic anywhere in either routine: the float control (flush-to-zero or not) changes nothing,
and no float status flag can rise.

## 1. Data and conventions

All fields are little-endian and may be unaligned. Addresses are unsigned 64-bit guest addresses; an address plus an
offset wraps modulo 2^64. "Signed" values are two's complement.

**Item.** An item is any guest address `p`; its **key** is the unsigned 64-bit word at `p` (its first 8 bytes). A
key of 0 means "no key".

**Item list** (`L`, 16 bytes):

| Offset | Size | Meaning |
|---|---|---|
| 0 | 8 | `S`, the address of the first slot |
| 8 | 4 | `count`, signed |
| 12 | 4 | `stride`, signed, in bytes |

A **slot** is an 8-byte word holding an item's address. The list's slots are visited in two different ways (sections
2.1 and 2.3), and the two only agree when `stride` is 8.

**Record** (48 bytes), one entry of the scratch table or the entry table:

| Offset | Size | Value written for a kept key |
|---|---|---|
| 0 | 8 | the key |
| 8 | 8 | 0 |
| 16 | 4 | 0 |
| 20 | 4 | not written |
| 24 | 8 | 0 |
| 32 | 8 | 0 |
| 40 | 8 | the item's address `p` |

Record `k` of a table at `T` is the 48 bytes at `T + 48 k`.

**The table is clear.** When a kernel is called, the routine has just set every byte of the table's first `capacity`
records to zero (`capacity` is the count the table was sized for: `n` in section 2, the owner's capacity in section 3).
A kernel may rely on this.

**The sort.** "Sort records `[0, m)` from largest key to smallest" means: afterwards the `m` records hold the same
48-byte records as before, permuted so that their keys, read as **unsigned** 64-bit numbers, do not increase from
record 0 to record `m - 1`. Records move whole (all 48 bytes). The library sort the game uses is not stable; where two
records in the range have equal keys the result is still determined here, because the only equal keys that can meet
in the range are zero keys of untouched (all-zero) records, which are byte-for-byte identical.

### 1.1 Visiting the slots (collection)

The collection visits slots at `S, S + 8, S + 16, ...` (8 bytes apart, whatever `stride` says), **stopping when the
next slot address equals `S + span`**, where `span = count × stride` computed as a signed 64-bit product of the two
signed 32-bit fields. The test is made after each visit, so:

- `span = 0`: no slot is visited (the routine checks this first);
- `span > 0` and a multiple of 8: exactly `span / 8` slots, `S` through `S + span - 8`;
- any other `span` (negative, or not a multiple of 8): the visit never meets the end and runs on through memory
  until a read faults. A kernel declines these (`SHAPE`).

### 1.2 Keeping the distinct keys

Each visited slot gives an item address `p` (the word in the slot) and its key `key(p)`. Keys of 0 are skipped. A
non-zero key is compared with the keys of records `[0, kept)` of the table, in memory as they stand; if one of them is
equal, the slot is skipped; otherwise record `kept` is written as in the record table above (key, the zeros, `p`) and
`kept` grows by one. The order of the kept records is therefore the order in which each key was first met, and the
item stored with a key is the **first** visited item carrying it.

Reads and writes interleave in this order (slot, key, comparisons, record write, next slot). A kernel that reads all
keys first and writes afterwards gives the same bytes only when no byte it writes is a byte the collection reads;
section 4 makes that a decline.

## 2. The placement index

Inputs: the placement array header `H`, the item list `L`, the scratch table `T` and the count `n` (signed 32-bit: the
list's count as it stood when the routine began; the routine sized both its arrays by it). The routine reaches this
point only with `n ≠ 0` and both arrays allocated; the scratch table holds `n` records, just cleared. The header's
first 8 bytes hold `D`, the address of the 16-bit index array (`n` entries).

### 2.1 Collect

`kept` starts at 0. Read `S`, `count` and `stride` from `L` (as they stand now) and visit the slots (1.1), keeping the
distinct keys (1.2) into `T`.

If `kept` is 0 at the end, the routine is done: nothing else is read or written.

### 2.2 Sort

`m` = the smaller of `n` and `kept`, both taken as **unsigned** 32-bit numbers. Sort records `[0, m)` of `T` from
largest key to smallest (1, "The sort"). Records from `m` to `kept - 1`, if any, stay in collection order. (With
`stride` 8 and `count = n`, `kept ≤ n`, so `m = kept`.)

### 2.3 Index

`idx` starts at 0. For each record `i` from 0 to `kept - 1` in order (all kept records, not only the `m` sorted ones):

1. Its key is read again **through the record's item address**: `k_i = key(p_i)`, where `p_i` is the 8-byte word at
   offset 40 of record `i`.
2. Search the list for the first slot whose item has key `k_i`: `S` and `stride` are read from `L` again, then for
   `j = 0, 1, ..., n - 1` (as a signed count), slot `j` is the word at `S + j × stride` (stride in bytes, sign
   extended), and the comparison is `key(slot j) = k_i`. The first `j` that matches ends the search.
3. If one matched: the 16-bit value `j mod 2^16` is stored at `D' + 2 × idx`, where `D'` is the header's first 8 bytes
   read again at this store, and `idx` grows by one. If none matched (only possible when the two visits of 1 and
   2.3 differ), nothing is stored for record `i` and `idx` does not grow.

With `stride` 8 and `count = n` (the game's lists), the search finds every kept key, and `j` is the slot position at
which the key was first met in 2.1. So index entry `i` is the position (mod 2^16) of the first slot carrying the
`i`-th largest distinct key.

### 2.4 What the call leaves

- Records `[0, kept)` of `T` as in 2.1 and 2.2 (byte 20 to 23 of each record untouched; they are zero).
- Index entries `[0, idx)` of `D` (2 bytes each).
- Nothing else: the header, the list, the items and every other byte are unchanged. The routine then releases the
  scratch table (game code) and returns 1.

## 3. The entry table

Inputs: the entry owner `O` and the item list `L`. The owner's fields:

| Offset | Size | Meaning |
|---|---|---|
| 88 | 8 | `T`, the address of the entry table |
| 96 | 4 | `capacity`, unsigned: the table's size in records |
| 104 | 2 | the ready word |
| 112 | 4 | `kept`, signed: the number of records kept so far |
| 116 | 1 | the busy byte |

The routine has just allocated the table, stored `T` and `capacity`, and cleared the table's `capacity` records. It
does **not** reset `kept`: a fresh owner holds 0 there, but the collection continues from whatever value is stored.

### 3.1 Steps, in the routine's order

1. Store the 16-bit value 1 at `O + 104` and the byte 1 at `O + 116`.
2. Read `S`, `count`, `stride` from `L` and visit the slots (1.1). For each slot with a non-zero key, `kept` and `T`
   are read from the owner again; the key is compared with records `[0, kept)` (as signed `kept`, sign extended: a
   negative `kept` makes the comparison run on through memory, a decline); a new key is written as record `kept`
   (at `T + 48 × kept`, `kept` sign extended) and `kept + 1` (32-bit) is stored at `O + 112` at once.
3. `m` = the smaller of the 32-bit words at `O + 96` and `O + 112`, both read again and taken as unsigned. If `m` is
   not 0, `T` is read again and records `[0, m)` are sorted from largest key to smallest (1, "The sort").
4. Store the byte 0 at `O + 116`.

When `kept` started at `k0 > 0`, records `[0, k0)` are cleared records (key 0, all zero) and every new key is written
after them; the sort then moves the new records to the front, in decreasing key order, and the `k0` zero records
after them.

### 3.2 What the call leaves

- `O + 104` = 1 (16-bit), `O + 116` = 0.
- `O + 112` = the final `kept`, when at least one key was kept; otherwise unchanged.
- Records `[0, kept)` of `T` as 3.1 leaves them (records move whole: with `k0 > 0` the zero records end up at
  positions `kept - k0` to `kept - 1`).
- Nothing else. The routine then marks the owner ready (game code) and returns 1.

## 4. When a kernel declines

A kernel declines (writes nothing, the game's code runs) in these cases. It may decline others only at the cost of
speed; `HARNESS.md` says which cases must be answered.

| Reason | When |
|---|---|
| `RANGE` | a byte the routine would read is not mapped: the list's 16 bytes, a visited slot, an item's key word, the header's first 8 bytes (section 2, only when `kept > 0`), the owner's fields |
| `STORE` | a byte the routine would write is refused by the store resolver: records `[0, kept)` of the table (section 2: when `kept > 0`; section 3: when a key was kept), index entries `[0, kept)`, the owner's words at 104, 112 (when written) and 116 |
| `ALIAS` | a byte the routine writes is also a byte it reads, or two written ranges overlap: written records or index entries, or the owner's written words, overlapping the list's 16 bytes, the visited slots, any visited item's key word, the header's first 8 bytes, or the owner's read fields (88 to 100, 112 to 115); the records overlapping the index entries |
| `SHAPE` | `span` neither 0 nor a positive multiple of 8 (1.1); section 2 with `n ≤ 0`, or `kept` would exceed `n`; section 3 with the starting `kept` negative or the final `kept` above `capacity`. A kernel may also decline (as `SHAPE`): section 2 when `stride` is not 8 or the list's `count` is not `n`; lists of more than 65,536 visited slots |

The checks in `RANGE`, `STORE` and `ALIAS` are on the ranges the call touches; zero-length ranges are empty. When
several reasons hold, any of them may be given.

A declined call writes no guest byte. An answered call writes exactly the bytes of 2.4 or 3.2, with the values given
there; bytes it would write with the value they already hold may be written or not.
