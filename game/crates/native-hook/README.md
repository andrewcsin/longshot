# native-hook

What a native area's hooks share. A native area runs pieces of the game's code on host kernels that give the game's
results bit for bit, from engine callbacks on hook sites ([hook sites](../../../docs/dev/reference/hooks.md)); the
cloth (`HOS_NATIVE_CLOTH`, [native-cloth](../../../docs/dev/reference/native-cloth/README.md)) is the first. Around its
kernels every such area needs the same few things; they are here, and the area's crate keeps only what is its own: its
layouts, its pieces and their names in the log, its kernels and their FFI, its hooks.

The crate holds no kernel, no site and no address of the game's, and logs no words of its own: the lines' heads and the
pieces' names are the area's.

## What it gives an area

| Module | What |
|---|---|
| `lib.rs` | `Mode` and `read_mode(switch)`: an area's switch (`=0` lifted, unset or `1` native, `check` both compared), by the switches' one rule (`switch_on`, `value_on`) |
| `regs` | `Regs`: the registers at the site, copied out (`Regs::of`, or `load` from a raw context) and put back (`put`, `store`: X and V only); the float status: FPCR.FZ (`fz`), the float-mode gate (`fpcr_plain`: FPCR at its default but FZ), FPSR never written: the lift raises no cumulative flag, so a kernel is told every one is set already (`FPSR_FLAGS`) and what it reports is dropped, the cloth's rule |
| `mem` | Guest memory checked by the host's range check alone (`host`, `span`), 64-bit addresses kept whole; `Span`'s loads checked against the range resolved; u16 scans of records checked once (`record_u16s`, `u16_span`, `top_u16`); `overlaps`; `mark` for the renderer's write watch |
| `check` | Check mode: a thread's `Scratch` for the copies, a `Part` (a region the call writes and its copy: `Part::copy`, `diff`, `diff_records`), and the registers a caller can see compared (`seen_diff`: x19-x29, SP, the low halves of v8-v15, the values handed back, FPSR; `kept_diff`: what a loop hands back, FPSR), each difference in words |
| `stats` | The counts: `Totals` (a `static`) and `Local` (a `thread_local!`), `P` pieces by `S` counts, the thread's table into the totals every 256 calls, the log's line at most every 10 s (`log_due`), the first mismatch said once (`first_report`); `Lines` packs an area's line of whole parts under the logger's limit |
| `declines` | Why records run lifted: a `Table` a piece, each declined call put down to one reason (`Why`: what, and how it was found), the reasons by records in at most two lines |

## Reading guest memory in a hook

Use `mem::hook_read(addr, &mut bytes)` for an ordinary load the replaced routine would execute at
this point. It copies directly into the hook's buffer. A start below guest `0x100000`, a start
outside the window, or a length exceeding the space left returns `false` before copying. Decline
so the lift handles the access. An empty read checks its start and touches no pages.

On Windows, `commit_on_touch` uses the faulting address regardless of which code issued the load.
On the first read of reserved memory it commits the aligned 64 KiB chunk and retries, including
after a decommit. Freshly recommitted pages supply zeros. A concurrent decommit races the load
just as it does in the lift. A genuine protection fault or unrecoverable commit failure propagates
as it would for the lift. Write watches toggle between read-only and read-write. Renderer-imported
pages retain their backing. Guest stacks use ordinary guest pages. The guard handled by
`stack_on_touch` protects a thread's native stack outside the guest window.

Linux maps the whole guest window readable. Discard leaves the mapping in place, so the same copy
observes the same bytes as the lift. Preserve the routine's load ordering and atomic operations.
Keep using `host_sys::mem::copy_out` for check-mode snapshots and the mod API, which may inspect
bytes the game never reads. Their Windows kernel read leaves reserved pages untouched.

## How cloth uses it

`game/crates/cloth` keeps its module names (`regs`, `mem`, `check`, `stats`, `declines`) and takes the general parts
from here:

- `regs.rs` and most of `mem.rs` are re-exports; `mem.rs` keeps the cloth's records of particle slots (`Records`,
  `BATCH_AT`);
- `check.rs` keeps the scratch's size (`SPAN`), its `Copies` (two regions, or the particle slots the records name),
  the pending answer at a loop's way out, and the compare's counting;
- `stats.rs` keeps the passes (`Pass`: names, capture names), the counts (`S`) and the words of its lines over a
  `Totals<14, 10>` and a `Local<14, 10>`;
- `declines.rs` keeps its switches (`HOS_CLOTH_DECLINES`, `HOS_CLOTH_CAPTURE`), the noted reason (a thread-local
  `Noted`), and the capture file, over a `Table` a pass.

An area's own copy of a module is a copy of its file here: nothing in it names another module of the crate but
`regs` (in `check`).

## Tests

```
cargo test -p native-hook
```

On the stand-in host (`host-sys`'s `fake`), game-free: guest ranges at 64 GB and just below the window's top (2^39)
in and out of range, the loads and scans past their span, FPSR, FPCR and NZCV left as the site had them, the
float-mode gate, the callee-saved compare
catching each changed register, check mode's copy catching a changed byte, the counts and their line, the declines'
reasons and lines, the mode's switch.
