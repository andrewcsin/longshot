# Visibility

`HOS_NATIVE_VISIBILITY` runs the box-against-view test through a C kernel. The worker callback uses the guest's
rounding controls, and the kernel answers whether the model's world box is visible. Calls outside the hook's
supported float modes or readable ranges go through the lift. See the [behavioural kit and provenance](../../../docs/dev/reference/native-visibility/README.md).

`HOS_NATIVE_VISIBILITY=0` leaves the entry callback uninstalled. With `check`, the callback runs the kernel and then
the lift. It returns the lifted result and logs any differences it finds. The routine has no guest-memory outputs.
Shutdown logs the total calls and the reasons for declines.

Longshot refuses an ExeFS patch that touches the site's signature, guards or entry point. It applies patches elsewhere
in the routine, and the kernel bypasses those edits on calls it answers. Use `HOS_NATIVE_VISIBILITY=0` for an ExeFS
patch that changes the box test.

The kernel is built as C11 at the game's CPU level with contraction disabled. Run the game-free tests with
`python -I scripts/dev.py cargo -- test -p visibility`.
