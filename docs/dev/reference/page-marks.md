# Page marks: the table's address (RX_MARK_DIRECT)

The lifted code's guest stores mark the 4 KB pages they touch in `a64_dirty`, the soft write watch's table
(`nx2/rtgen.py`'s `A64_MARK`), and the renderer takes those marks with an acquire exchange and reads the pages. On the
default path:

- A store marks only when its first byte is on a page the GPU maps (`RX_MARK_BITMAP`, on by default: one bit a page in
  `a64_gpu_pages`, `host/mark_bitmap.c`); `RX_MARK_BITMAP=0` marks every store.
- A marked store stores two marks, its first byte's page and its last byte's, both release stores, even when the two
  are the same page.
- Not every guest store marks: stores through SP and the frame pointer are left unmarked, and the lifter may coalesce
  stores; the host's own guest stores mark through the same `a64.h`.
- The index is the address over 4 KB, masked into the table (`A64_DIRTY_AT`): the table covers the whole 512 GB guest
  window, and a stray address marks a wrong page, never memory past the table.

## What a mark costs

Guest loads and stores themselves are a single instruction each, `mov reg, [A64_MEM + guest register + imm]`. A mark is
a few instructions around its byte store: the address (plus `n - 1` for the last byte), `shr 12`, the mask, the store,
and the table's address. On MinGW the table's address is loaded from its `.refptr.a64_dirty` slot, and loaded again
after guest stores, because a guest store could alias the slot. How often, over the game's lifted functions, was
counted locally; those per-function counts are not published.

## RX_MARK_DIRECT=1

A build switch (compile only: not in the lift key; off by default), read at each build. With it on, the generated
`a64.h` declares the table hidden (clang; `nx2/rtgen.py` `write(mark_direct=True)`, `nx2/build.py` `rt_header`), so
code reaches it with `lea a64_dirty(%rip)` and never loads a slot. The table is the executable's own (`rt/a64_rt.c`);
nothing outside it names it. The lifted code and the host's files both include that header.

- **The index keeps its mask** and the marks stay release stores: only the table's address changes.
- Unset, empty, `0`, `off`, `false` or `no`: `a64.h` is main's, byte for byte, so the lifted objects' keys do not change.
- The build's log says `build: RX_MARK_DIRECT=1: ...` when it is on, so an A/B run can tell which executable it took,
  and a development pack (`dev.py pack`) with it on builds the game even when no file changed.
- A base is built without it, from `dev.py packs base` (a base you name) as from `dev.py base` (the shared one, which runs
  it): a base is every A/B's off side, and the shared one is keyed by its commit alone, whichever order the builds come in.
- Turning it off is unsetting it and building again (or going back to an executable built without it): an executable
  keeps what it was built with.
- The switch is compile-only: a build that changes it compiles the lifted code and the host's files again, and
  translates the game again only where the translated C is gone. A development checkout's `work` folder keeps it, and
  so does `LONGSHOT_KEEP_BUILD_FILES=1`; a player's build folder lets it go after the build, so changing the switch
  there translates the game again. For an A/B, build with `LONGSHOT_KEEP_BUILD_FILES=1` (or in a development checkout)
  with the switch unset, copy the game folder, then build with it on.

`tests/test_mark_direct.py` checks the header both ways, the hidden declaration and the release marks in the IR, that
the assembly names `a64_dirty` itself with the switch on where main's MinGW code loads `.refptr.a64_dirty`, and runs a
lifted-shaped loop with the switch off and on, over unaligned stores that cross pages and polls that take the marks:
the marks left, the polls taken, the registers and memory are the same, and the index stays in the table at the guest
window's edge.

### Not kept: the unmasked index

The earlier form of this switch also dropped the mask from the index (`a >> 12`, one instruction less a mark), on
the grounds that an address past the window had already faulted at its data store. Review asked for the
bounds to stay, and they did: a bad guest address can land in writable host memory past the reservation, so a completed
data store does not prove the index is inside either table.

## Measured on the branch it came from

A synthetic lift probe (a scratch harness, not in the repository, on a local performance branch with other lift changes
in both sides, another PC) measured the dropped form, the unmasked index with the hidden table: -2.9 % to -3.6 %
dynamic instructions, exact against Unicorn. That figure belongs to the unmasked form, which is not kept. The hidden
declaration alone drops a load and leaves the instruction count the same; it has not been measured on its own, in the
probe or in play.

## Measured and not kept

Counted locally over the game's lifted functions (the counts are not published):

- **One mark for an atomic, exclusive or acquire-release access.** It is exact: the architecture faults on misaligned
  ones, so they cannot cross a page. Few marks are of this kind, and each sits after a locked instruction that costs
  far more, and it would change the lifted text. Not done.
- **The second mark for accesses proven aligned.** No other base is provable at lift time. Stores through SP and the
  frame pointer are already unmarked, and clang folds constant addresses itself.
- **Marks for stores through SP-derived registers.** These would rest on "a guest stack is never GPU-visible", which
  the host does not check. Left out.

The one form that would halve the mark stores is a single mark at the first byte's page, with every reader of the
marks (the capture's copies, the collection, `rx_buffer`) taking each marked run 15 bytes into the next page. It
changes the renderer's side, so it is not done here.
