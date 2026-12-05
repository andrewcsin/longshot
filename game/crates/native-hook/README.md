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
| `check` | Check mode: a thread's `Scratch` for the copies, a `Part` (a region the call writes and its copy: `Part::copy`, `diff`, `diff_records`), and the registers a caller can see compared (`seen_diff`: x19-x29, SP, the low halves of v8-v15, the v registers in its mask whole, FPSR, but not x0-x18 or NZCV: an integer result is the area's to compare; `kept_diff`: the x and v registers in its masks, FPSR, but not NZCV, which `store` does not hand back either), each difference in words |
| `stats` | The counts: `Totals` (a `static`) and `Local` (a `thread_local!`), `P` pieces by `S` counts, the thread's table into the totals every 256 calls, the log's line at most every 10 s (`log_due`), the first mismatch said once (`first_report`); `Lines` packs an area's line of whole parts under the logger's limit |
| `declines` | Why records run lifted: a `Table` a piece, each declined call put down to one reason (`Why`: what, and how it was found), the reasons by records in at most two lines |

## Reading guest memory in a hook

**The rule every hook keeps.** On a call it answers, a hook reads guest memory only on pages (4 KiB) the game's routine
also reads on that call, or inside the game image (committed when the game starts, never decommitted). It may copy
whole spans whose ends the routine reads, so it can read some bytes the routine skips, but it never touches a page the
routine would not, so it cannot commit memory, touch a guard page or fault where the routine would not. Reads leave
nothing the game can observe. Writes match the routine's byte for byte: the bytes it writes, with its values. Where a
hook cannot know in advance that the routine reads a page on that call, it uses a guarded read (`copy_out`, below) or
declines the call.

The ways to read, in those terms:

- `mem::host`, `mem::span`: a host pointer to a resolved range, whose loads go straight to the pages; for ranges on
  pages the routine reads on that call.
- `mem::hook_read`: a plain copy of a span on pages the routine reads on that call; the span may include bytes the
  routine skips between or beside the ones it loads.
- `host_sys::mem::copy_out`: a guarded copy for a page the hook cannot know the routine reads on that call (a probe
  ahead of the routine, check mode's snapshots; the mod API reads this way too): it fails instead of faulting and never
  commits a page. On Windows it is a system call (`ReadProcessMemory`), so it costs more than a plain copy.
- The game image (`host_sys::info::main_image`, `image_span`): always committed, so a hook may read in it on any call.

`mem::hook_read(addr, &mut bytes)` copies guest bytes from pages the replaced routine reads on that call. What it
guarantees:

- It returns `false`, copying nothing, when the start is below guest `0x100000` or any byte is outside the guest window
  (an empty read checks its start the same). The hook declines then, and the lift makes the access.
- Otherwise it copies and returns `true`. On Windows a reserved or decommitted page is committed on touch
  (`commit_on_touch` takes the faulting address whatever code made the load) and reads as zeros, as it does for the
  lifted load (on a page the routine reads, the routine's own load would commit it the same); Linux maps the whole
  window readable. A concurrent decommit races the copy as it races the lifted load.
  A real protection fault, or a commit that fails, is raised as it would be for the lift. Write-watched pages read the
  same either way, renderer-imported pages keep their backing, and guest stacks are ordinary guest pages
  (`stack_on_touch` guards the host's native stacks, which are outside the window).
- It is a byte copy (`memcpy`) and nothing more: no width is read in one load, and it orders nothing against other
  threads. A value another thread stores during the call can be torn, where the lifted routine's aligned load would
  not be. Use it for data no other thread writes while the routine runs.

The cloth does not use `hook_read`: its hooks read through `Span`s (`span`, resolved once a call). Its callers are
the areas after it.

On the stand-in host (`host-sys`'s `fake`), a range with any byte nothing maps is declined, so a test sees a read of
memory it never set up; `fake::set_unmapped_reads_zero(true)` gives the host's zeros instead.

## Patched code runs translated

A mod's ExeFS patch can change an instruction anywhere in a routine, not only at a site's signature or guards, and
the build takes it. A kernel answers with the stock routine's behaviour, so a hook answers only where no patch of the
build writes a byte of the code it stands in for: the routine, and every routine it calls that the kernel does not
call back through the game. `host_sys::info::exefs_overlaps` says so from the build's `exefs_ranges.txt`
(`Some(false)`); `Some(true)` (patched) or `None` (an older build, or a host that cannot tell) leaves the call to the
translation. The ranges are published once at the game's start (`longshot-game`'s `switches::apply`, after the hooks
are installed and before the first guest instruction), so a piece asks on its first call and keeps the answer: a
[`Stock`](src/stock.rs) a piece, `Stock::new(spans)`, and `is_stock()` before any guest memory is read. A piece found
patched counts its calls as declined, with the reason.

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

## Flat guest memory for C kernels

`host_sys::mem::kernel_window(end)` gives a kernel the host address for guest zero when the entire requested window exists. A kernel using this interface checks each complete range in 64-bit guest coordinates before dereferencing. The caller checks output spans against the image and marks guest stores. The fake maps only the regions a test requests. It can back sparse guest ranges when a process address-space cap prevents a full reservation. Its platform mapping dependencies, `libc` and `windows-sys`, are enabled by the fake feature.
