# Visibility

The native box-against-view test was slower (50.00 ns against 19.58 ns), left unwired. The Windows release harness
measured main, the branch with the site off (20.13 ns), and the branch with it on over 320 ordinary cases. It ran 51
interleaved rounds in each of three quiet trials. The previous native callback measured 36.41 ns per call in the
production-hook survey. The site was removed from the builder table so the lift runs without a site flag check. Those
numbers are for the earlier hook, which copied the whole volume prefix and the box up front; the current hook runs the
kernel up to twice for the volume's box and once per plane it reaches, and has not been measured.

This crate is reference material: nothing in the tree calls `box_test_callback` or `end`, no site table has a row for
the box test, and the game never runs this code. The offline check against the game's own routine runs on each
developer's own dump and is not in this repository. In the repository the crate's unit tests stand in for it: they run
the kernel and the callback on the stand-in host with made-up inputs.

The callback passes the guest's flush-to-zero setting and checks the other FPCR controls and the host float mode. It
keeps the read rule every native hook keeps (`native-hook`'s README: guest memory only on pages the routine reads on
that call), and more: it reads only the guest bytes the routine reads for that input, at the point the routine is sure
to read them. The reproof's audit found 0 bytes read that the routine does not read. In the routine's order:
the box word; when it is set, the volume's minimum corner and the model's maximum, then the other two corners unless
those two cull; the plane count once the volume's box keeps the model's; the model's box when there are planes; and
each plane once every plane before it has kept the box. The kernel answers each half of the volume's box test first,
then each plane as its only plane, in order. Declines leave the guest context and memory untouched. See the
[behavioural kit and provenance](../../../docs/dev/reference/native-visibility/README.md).

A harness selects the native or check callback before it places the site. Check mode runs the kernel and the lift,
returns the lift's result and reports mismatches. It runs the lift at the routine's address in build e0f3ccfa
(`layout.rs`), so a harness for another build must check that the site resolved there first. Both modes count declines
and report the totals at shutdown.

The kernel is built as GNU C11 at the game's CPU level with contraction disabled. Run the game-free tests with
`python -I scripts/dev.py cargo -- test -p visibility`.
