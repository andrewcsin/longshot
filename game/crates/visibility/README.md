# Visibility

The native box-against-view test was slower (50.00 ns against 19.58 ns), left unwired. The Windows release harness
measured main, the branch with the site off (20.13 ns), and the branch with it on over 320 ordinary cases. It ran 51
interleaved rounds in each of three quiet trials. The previous native callback measured 36.41 ns per call in the
production-hook survey. The site was removed from the builder table so the lift runs without a site flag check.

The C kernel and its Rust callback remain available to offline harnesses. The callback passes the guest's flush-to-zero
setting, checks the other FPCR controls and the host float mode, and copies the two input ranges with guarded guest
reads. If the kernel needs planes beyond the fixed prefix, the callback extends the checked copy. Declines leave the
guest context and memory untouched. See the [behavioural kit and provenance](../../../docs/dev/reference/native-visibility/README.md).

The harness selects the native or check callback before it places the site. Check mode runs the kernel and the lift,
returns the lift's result and reports mismatches. Both modes count declines and report the totals at shutdown.

The kernel is built as GNU C11 at the game's CPU level with contraction disabled. Run the game-free tests with
`python -I scripts/dev.py cargo -- test -p visibility`.
