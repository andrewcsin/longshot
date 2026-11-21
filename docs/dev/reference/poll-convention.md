# The interrupt poll's calling convention (RX_POLL_PRESERVE)

Lifted loops poll at every back edge (`nx2/poll.py`): a relaxed load of `c->poll` and, when it is set, a call of
`a64_poll_cur()`, which calls the virtual cores' checkpoint (`host/mkw_glue.c`, `hos_vcore_checkpoint`). The call is
almost never made, but under the C convention it clobbers the caller-saved registers, so every polled loop moves its
live values into callee-saved registers, or spills them, to keep them across a call that does not happen.

`RX_POLL_PRESERVE=1` (a build switch, compile only: not in the lift key; off by default) declares `a64_poll_cur` with
clang's `preserve_most`: the call keeps every general-purpose integer register but R11 for its caller. The vector and
floating-point registers are still the caller's to save, as under the C convention.

- The declaration is in the generated `a64.h` (`nx2/rtgen.py` `write(poll_preserve=True)`, `nx2/build.py`
  `rt_header`), which the lifted code and the host's files both include, so callers and the definition cannot disagree.
  `host/mkw_glue.c`'s definition takes the convention from that declaration: the attributed function saves the
  registers the convention keeps before it calls the checkpoint, and restores them after. The checkpoint may give the
  virtual core up and take one again; it runs on the same stack either way, and what keeps the registers is the
  attributed wrapper.
- Unset, empty, `0`, `off`, `false` or `no`: `a64.h` is main's, byte for byte, so the lifted objects' keys do not change.
  The switch is read at each build.
- The native build only: the emulator-hosted DLL polls through `a64_poll(c)` (`A64_POLL_CTX`) and gets main's header.
- Only clang on x86-64 has the attribute; elsewhere the header keeps the C convention whatever the switch says.
- The build's log says `build: RX_POLL_PRESERVE=1: ...` when it is on, so an A/B run can tell which executable it took,
  and a development pack (`dev.py pack`) with it on builds the game even when no file changed.
- A base is built without it, from `dev.py packs base` (a base you name) as from `dev.py base` (the shared one, which runs
  it): a base is every A/B's off side, and the shared one is keyed by its commit alone, whichever order the builds come in.
- The switch is compile-only: a build that changes it compiles the lifted code and the host's files again, and
  translates the game again only where the translated C is gone. A development checkout's `work` folder keeps it, and
  so does `LONGSHOT_KEEP_BUILD_FILES=1`; a player's build folder lets it go after the build, so changing the switch
  there translates the game again. For an A/B, build with `LONGSHOT_KEEP_BUILD_FILES=1` (or in a development checkout)
  with the switch unset, copy the game folder, then build with it on.

`tests/test_poll_preserve.py` checks the header both ways, the declaration and the calls in the IR, and runs two
lifted-shaped loops linked with the real `a64_poll_cur` (cut out of `host/mkw_glue.c`, compiled with the host's flags)
over a checkpoint stand-in that overwrites every caller-saved integer register: the registers, memory, marks and polls
taken are the same with the switch off and on, and a definition built without the switch under callers built with it
goes wrong, which the check sees.

## Measured on the branch it came from

A synthetic lift probe (a scratch harness, not in the repository, on a local performance branch with other lift changes
in both sides, another PC): -0.5 % to -1.2 % dynamic instructions with the switch on, exact against Unicorn. Counts over
the game's lifted functions were taken locally too; they are not published. Nothing was timed in the game for this
switch alone.
