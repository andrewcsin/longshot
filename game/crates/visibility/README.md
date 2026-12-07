# Visibility

The native box-against-view test is slower than main's lift through the production hook (84.89 ns against 19.88 ns a
call), left unwired. That timing (2026-12-06, at daf09823, the current hook) ran main's lift, the branch with the site
off (20.13 ns) and the release callback through the real site, its site row restored in a scratch copy, over 320
ordinary cases: each the median of three interleaved trial medians of 28 rounds on one pinned core, total CPU under
10 %. The current hook runs the kernel up to twice for the volume's box and once per plane it reaches, reading each
input where the routine reads it (6.73 host reads a call); the earlier hook, which copied the whole volume prefix and
the box up front, measured 39.55 against 19.58 ns. The site was removed from the builder table so the lift runs without
a site flag check.

This crate is reference material: nothing in the tree calls `box_test_callback` or `end`, no site table has a row for
the box test, and the game never runs this code. The offline check against the game's own routine runs on each
developer's own dump and is not in this repository. In the repository the crate's unit tests stand in for it: they run
the kernel and the callback on the stand-in host with made-up inputs.

The callback passes the guest's flush-to-zero setting and checks the other FPCR controls and the host float mode. On
`main`'s game threads since #2235 the host float mode follows FPCR.FZ (MXCSR `0x9FC0`, FTZ and DAZ set, while the game
runs with FZ), so that check would decline every such call; a wiring would enter the kernel through
`native_hook::fp::at_default` (the default word `0x1F80`, the caller's put back) in place of the check. It keeps the
read rule every native hook keeps (`native-hook`'s README: guest memory only on pages the routine reads on that call),
and more: it reads only the guest bytes the routine reads for that input, at the point the routine is sure to read them.
The reproof's audit found 0 bytes read that the routine does not read. In the routine's order: the box word; when it is
set, the volume's minimum corner and the model's maximum, then the other two corners unless those two cull; the plane
count once the volume's box keeps the model's; the model's box when there are planes; and each plane once every plane
before it has kept the box. The kernel answers each half of the volume's box test first, then each plane as its only
plane, in order. Declines leave the guest context and memory untouched. See the [behavioural kit and
provenance](../../../docs/dev/reference/native-visibility/README.md).

A harness selects the native or check callback before it places the site. Check mode runs the kernel and the lift,
returns the lift's result and reports mismatches. It runs the lift at the routine's address in build e0f3ccfa
(`layout.rs`), so a harness for another build must check that the site resolved there first. Both modes count declines
and report the totals at shutdown.

The kernel is built as GNU C11 with clang at the game's CPU level (the target's baseline when cargo is given none) with
contraction disabled, as `native-build` sets out. Run the game-free tests with
`python -I scripts/dev.py cargo -- test -p visibility`.
