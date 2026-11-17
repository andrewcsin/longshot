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
| `sync_over_gpu` | A mirror sync does not copy a capture's page over GPU words the capture cannot hold | The GPU wrote the page in a submission that was not done when the capture was made, and the capture did not mark the page late (the write-back was not recorded yet), so nothing waited for it or fixed it. The sync put the older words back over the GPU's. Whether this is behind the exposure steps and dark frames still reported is what the count is for: it has not been measured yet |
| `sync_over_gpu_only` | A mirror sync does not copy the CPU's page over one the GPU wrote through a pointer | Words a shader wrote through a table pointer or a wide binding are in the mirror alone and are never written back. A CPU write anywhere on the page copied the whole page over them |
| `live reads` | Nothing the replay reads comes from live guest memory (design rule 2) | Dirty pages a sync copied from guest memory as it is at the replay, by why no capture had them: `never captured`, `written since their capture` (by the collection or the replay itself), `capture retired` (its buffer was let go), `not copied by their capture` (the capture had no buffer, or was larger than a capture copies) |
| `gen_back`, `gen` | The page generation counter does not wrap | The counter is 32 bits and 0 means "never written". `gen` gives its value, how far it moved since the last summary, its speed and the hours until it would wrap at that speed. `gen_back` counts a step backwards, which is a wrap |

A line for one case names the page and the pool, or the submission. The shape of the lines, with made-up numbers:

```
vk: mem check: sync_over_gpu #1: a sync copies a capture's page 0x7ffe4c1000 (pool 0x7ffe400000) over the GPU's write in submission 4812: the capture was made with the GPU at 4809 and did not mark the page late
```

The summary (made-up numbers again):

```
vk: mem check: 600 submits: take_open 0, collect_open 0, seq_mismatch 0 (0 of 600 takes not paired), sync_over_gpu 3, sync_over_gpu_only 41 (of 18250 pages synced), gen_back 0; live reads: 12 never captured, 77 written since their capture, 0 capture retired, 0 not copied by their capture; gen 2210344 (+95312, 9641 a second, wraps in 123.7 h at this rate); 5120 pages tracked (0 table resets, 2 ranges too large to note)
```

The counts are totals since the start, not per 600 submits.

## What it does not see

- A GPU write of more than 64 MB in one binding is not noted page by page (`ranges too large to note`), so a sync over
  one of its pages is not counted.
- `sync_over_gpu` compares with the GPU's progress when the capture was made. With `RX_VK_CAPTURE_WAIT=0` that progress
  is not recorded, and the count is too high.
- `sync_over_gpu_only` is by page: the CPU's write and the GPU's words may be different words of the page. A count
  says the GPU's words were overwritten, not that anything read them after.
- The host's writes with no mark are not checked here. `tests/test_host_guest_writes.py` holds the host's bulk writes
  to the rule by their text; a run-time audit (a hash of clean pages between collections) is not written yet.
- It keeps a record a page for the pages a capture took or the GPU wrote, up to about two million; past that the
  records are dropped and counted (`table resets`), and the counts that need them start again.

## Where it is

`gpu/vk/mem_check.h` holds the rules and the counters, with no Vulkan in it; `tests/test_mem_check.py` drives it with
made-up events, one sequence per rule. The hooks are in `gpu/vk/vk_memory.cpp` (`memory_capture_submit`,
`memory_take_capture`, `memory_capture_now`, `memory_stamp_gpu`, `memory_note_gpu_write`, `mirror_sync`) and
`gpu/vk/vk_replay.cpp` (`submit_q` and the job that runs a submit, which carry a capture's number from the submit to
its take; `submit_memory_work`, once a submission).
