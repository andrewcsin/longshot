# Visibility

`HOS_NATIVE_VISIBILITY` runs the box-against-view test through a C kernel. The worker callback passes the guest's
flush-to-zero setting and requires the other FPCR controls to be at their defaults. Calls outside the hook's supported
float modes or readable ranges go through the lift. See the [behavioural kit and provenance](../../../docs/dev/reference/native-visibility/README.md).

`HOS_NATIVE_VISIBILITY=0` leaves the entry callback uninstalled. With `check`, the callback runs the kernel and then
the lift. It returns the lifted result, counts mismatches and logs the first mismatch's detail. The routine has no
guest-memory outputs. Shutdown logs the total calls and the reasons for declines.

Longshot refuses an ExeFS patch that touches the site's signature, guards or entry point. It applies patches elsewhere
in the routine, and the kernel bypasses those edits on calls it answers. Use `HOS_NATIVE_VISIBILITY=0` for an ExeFS
patch that changes the box test.

The kernel is built as GNU C11 at the game's CPU level with contraction disabled. Run the game-free tests with
`python -I scripts/dev.py cargo -- test -p visibility`.
