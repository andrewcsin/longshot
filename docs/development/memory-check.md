# The memory check (`RX_VK_MEM_CHECK=1`)

A diagnostic for the renderer's memory sync, off by default. It changes nothing in what the renderer does and never
stops the game: it counts breaks of the rules the sync rests on, logs the first eight of each kind, and writes one
summary line every 600 submits. Unset, each of its hooks costs one test of a flag.

Set it in `longshot_env.txt` or the environment, play the area you are looking at, and search `longshot_log.txt` for
`vk: mem check`.

## Why it exists

The renderer keeps several copies of the game's memory: the pages captured at each submit, the mirrors in VRAM, the
shadows the write-back compares against. Which copy of a page is the newest is spread over several tables, and the
rules that keep them agreeing are written as comments beside the code that relies on them
([design notes, rule 2](../design.md#4-the-lessons-from-mkw-as-rules-here) is the only one in the docs). Most of the
flashes and stale frames fixed so far were two of those tables disagreeing. The check states six of the rules as
counters, so a run says which one broke and on which page, instead of a picture that is wrong for a frame.

## What it counts

| In the log | The rule | What a count means |
|---|---|---|
| `take_open` | A submission's capture is taken only between recordings | A capture was taken while a recording was open. The take stamps CPU pages with a new generation, and the recording's end marks every pool it synced as current: those pages are then taken for synced and may never reach their mirror |
| `collect_open` | The written pages are collected only between recordings | The same, for the collection of the pages no capture took |
| `seq_mismatch` | A submission takes the capture its own submit made | Captures and submissions are paired by their place in a queue. The check numbers each capture; a take that gets another number (or none, or one where none was made) means the pairing slipped, and every submission after it reads another submit's memory. `takes not paired` beside it counts takes that came with no number to expect: a path the check does not cover, not a break |
| `sync_over_gpu` | A mirror sync does not copy a capture's page over GPU words the capture cannot hold | See below: `changed` is a break, `same` and `not judged` are not |
| `sync_over_gpu_only` | A mirror sync does not copy the CPU's page over words the GPU wrote through a pointer | The same three counts, for pages a shader wrote through a table pointer or a wide binding: those words are in the mirror alone and are never written back |
| `pages late at the replay` | (not a break) | Pages of a capture that only the replay found late: written back from a mirror by a submission recorded after the game's thread made the capture (`RX_VK_LATE_AT_REPLAY`, on by default). Before that fix these were `sync_over_gpu` candidates |
| `live reads` | Nothing the replay reads comes from live guest memory (design rule 2) | Dirty pages a sync copied from guest memory as it is at the replay, by why no capture had them: `never captured`, `written since their capture` (by the collection or the replay itself), `capture retired` (its buffer was let go), `not copied by their capture` (the capture had no buffer, or was larger than a capture copies) |
| `gen_back`, `gen` | The page generation counter only goes up | The counter is 64 bits (it was 32, and at the 23,000 a second measured in play came round in about two days). `gen` gives its value, how far it moved since the last summary and its speed. `gen_back` counts a step backwards |

### The two sync rules: candidates, then the bytes

The records alone cannot say that a sync lost anything. A written binding covers pages the GPU never touches, and a
sync that puts back the bytes the mirror already had is harmless. So the two rules are told in two steps.

1. **A candidate**, by the records. For `sync_over_gpu`: the sync copies a capture's page, the GPU wrote the page in a
   submission that was not done when the capture was made, and the page is not late in that capture (a late page waits
   for the write-back or is fixed). For `sync_over_gpu_only`: the GPU wrote the page through a pointer.
2. **The verdict**, by the bytes. The renderer reads the mirror's page back as it is before the sync (a copy into a
   small buffer, recorded ahead of the sync in the same uploads), and when the GPU is done with that recording
   compares three copies of the page: what the last sync of the page copied (prev), what this one copies (cur), and
   the mirror before it. A word the CPU left as it was (cur equals prev) that the mirror held differently can only
   have been written by the GPU, and the sync replaced it.
   - `changed`: at least one such word. This is a loss, counted as a break and logged.
   - `same`: none. The sync put back what was there, or only changed words the CPU changed. `unbound` beside it
     counts the ones in a sparse mirror's block with no memory: the GPU cannot have written there.
   - `not judged`, by reason: `first sync seen` (no earlier sync of the page to compare with), `read-backs pending`
     (more than 2,048 candidates waiting for the GPU at once), `past the pages followed` (more than 32,768 pages
     followed), `other` (no bytes to copy from, no read-back buffer, no mirror).

A page of a sparse mirror (the default on a card with mirrors) is read back like any other when its block has memory.

A `sync_over_gpu` candidate is also counted by how it came to be one, from the write-backs recorded for its page when
it is synced, and the first eight of each path are logged (`sync_over_gpu candidate (...)`) whatever their verdict:

| Path | What it is | What to do with it |
|---|---|---|
| `no write-back` | A written binding covers the page and nothing wrote the page back since the capture's view of the GPU: the GPU did not write this page, or its write-back is left out (`wb_learn.h`), and its words are in the mirror alone | The verdict says whether a word was lost. A loss here is the same kind as `sync_over_gpu_only`'s |
| `in place` | The newest write-back of the page is one the GPU made in guest memory (no mirror at that binding) | The capture lacks those words. `RX_VK_LATE_AT_REPLAY=2` makes such a page late; it waits at the take |
| `mirror write-back not late` | A mirror wrote the page back since the capture's view, and the page is not late | Should be 0 with `RX_VK_LATE_AT_REPLAY` on: any here is a hole in the fix. With `=0` these are the cases the fix is for |

A word that the CPU and the GPU both changed is not counted either way: the bytes cannot say whose is newer.

A logged case says what the page is, with what the renderer knows: the pool's size and kind (a shadow, written
through pointers, a written binding), whether the game reads the page back (`invalidate`) and waits for it, the
submissions that last wrote it back and how (the diff pass, a whole copy, in place), and for `sync_over_gpu` what
wrote it on the GPU: a storage buffer a program writes, with the program's key (search the log for the key), or a
copy or fill. The shape of a line, with made-up numbers:

```
vk: mem check: sync_over_gpu #1: a sync of page 0x108c6f2000 (pool 0x108c000000) from a capture replaced 6 words the GPU wrote, which the CPU had not changed since the page's last sync (first at +0x40: the mirror had 3f1c2a00, the capture has 00000000); written by a storage buffer the program writes (5b0c9f6e21d4a377) in submission 96300, the capture made with the GPU at 96296 and the page not late; pool of 65536 KB, with a shadow, a written binding; a page the game reads back (invalidate) and waits for; last written back by submission 96300 (diff pass 96300, whole copy 0, in place 0), the GPU now at 96304
```

The summary (made-up numbers again):

```
vk: mem check: 600 submits: take_open 0, collect_open 0, seq_mismatch 0 (0 of 600 takes not paired); sync_over_gpu: 0 changed, 2 same (0 unbound), 1 not judged (of 3 candidates; not judged: 1 first sync seen, 0 read-backs pending, 0 past the pages followed, 0 other; candidates by path: 3 no write-back, 0 in place, 0 mirror write-back not late); sync_over_gpu_only: 12 changed, 240 same (31 unbound), 20 not judged (of 272 candidates; not judged: 20 first sync seen, 0 read-backs pending, 0 past the pages followed, 0 other); 72400 pages synced, 85 pages late at the replay; gen_back 0; live reads: 0 never captured, 0 written since their capture, 224 capture retired, 0 not copied by their capture; gen 2210344 (+13810, 23016 a second); 5120 pages tracked, 310 followed, 14 large ranges (0 table resets, 0 ranges too large to note)
```

The counts are totals since the start, not per 600 submits.

### Reading a run after the late pages' fix

With `RX_VK_LATE_AT_REPLAY` on (the default), a page a mirror's write-back wrote after the capture's view of the GPU
is late by the time the check hears of the take, so it is not a candidate: `pages late at the replay` rises where
`sync_over_gpu` candidates did before. What is left as a `sync_over_gpu` candidate is a page the GPU's binding covered
that no mirror's write-back wrote since the capture (a write-back left out, or a write in place); its verdict says
whether anything was lost. `RX_VK_LATE_AT_REPLAY=0` gives the count before the fix, for an A/B.

## What it costs

Unset: one test of a flag at each hook. Set, a few per cent of the frame rate (about 7% in Kokiri Forest on an RTX
3090). Where it goes: a lock and a hash lookup for every dirty page a mirror sync copies (some 130 a submit); a record
written for every page of every binding the GPU writes, at every draw and dispatch that binds one; two or three
record updates for every page of every capture; and for a candidate, 8 KB copied on the CPU, a 4 KB copy on the GPU and
its compare.

## What it does not see

- A GPU write of more than 64 MB in one binding is kept as a range, not page by page (`large ranges`): every page
  of it is a candidate as if written. Past 4,096 distinct ranges the rest are dropped (`ranges too large to note`).
- A sparse mirror's block that was given memory again after a release has lost what the GPU wrote there before: the
  read-back then compares fresh memory, and a `changed` on such a page is the release's loss, not the sync's.
- A candidate's verdict compares with the last sync of the page the check saw. The check follows a page from its first
  time as a candidate; a word the CPU changed and changed back between two syncs it compared reads as left alone.
- A page fixed on the GPU (a late page) is compared as its capture holds it on the CPU side, before the fix.
- With `RX_VK_CAPTURE_WAIT=0` the GPU's progress at a capture is not recorded, and every capture's page the GPU ever
  wrote is a candidate.
- The host's writes with no mark are not checked here. `tests/test_host_guest_writes.py` holds the host's bulk writes
  to the rule by their text; a run-time audit (a hash of clean pages between collections) is not written yet.
- It keeps a record a page for the pages a capture took or the GPU wrote, up to about two million; past that the
  records are dropped and counted (`table resets`), and the counts that need them start again.

## Where it is

`gpu/vk/mem_check.h` holds the rules and the counters, with no Vulkan in it; `tests/test_mem_check.py` drives it with
made-up events, one sequence per rule. The hooks are in `gpu/vk/vk_memory.cpp` (`memory_capture_submit`,
`memory_take_capture`, `memory_capture_now`, `memory_stamp_gpu`, `memory_note_gpu_write`, `mirror_sync` with
`mem_check_sync` and `mem_check_probes_resolve` for the read-back) and `gpu/vk/vk_replay.cpp` (`submit_q` and the job
that runs a submit, which carry a capture's number from the submit to its take; `submit_memory_work`, once a
submission). `gpu/vk/vk_draw.cpp` says which program writes a storage buffer (`memory_check_writer`).
