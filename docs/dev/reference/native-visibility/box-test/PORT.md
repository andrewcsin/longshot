# Box-against-view hook

The hook was placed as `visibility.boxTest`, a worker `entry` site with `can_return = true`. That row was removed from
the site table after the native hook measured slower than the lift, and no harness in this repository places the site.
The routine takes the view's culling volume in the first integer argument and the model's world box in the second. It
returns 0 or 1 in the integer return register. Both inputs are read-only. Placement over the pinned image found one
match.

The caller audit found 14 direct calls in six functions. Each reads the return value. No path reads any of the
leaf's scratch values or condition flags after the call before redefining them. Five call sites do keep their
own caller-saved vector values across the leaf, which preserves them. The hook writes only the return register,
preserving those vectors as well as callee-saved state. The leaf calls no other routine.

The hook requires the volume above the null page. It reads only what the routine reads for that input (byte for
byte: the reproof's audit found 0 extra bytes, more than the page-level read rule every native hook keeps), with
`hook_read`, once the routine is sure to read it: the box word; when it is set, `Vmin` and `Bmax`, then `Vmax` and
`Bmin` unless the first two cull (spec section 2); the plane count once the volume's box keeps the model's; the model's
box when there are planes; and each plane's 20 bytes once every plane before it has kept the box. The kernel runs on
local copies: with the box word set, first step 1 of the volume's box with no plane and `Vmax` and `Bmin` zeros (0 > 0
keeps every lane in step 2), then the whole box; a count below 1 then answers 1; then each plane as its only plane
with the box word clear, stopping at the first that culls.
A plane read that fails, or a count past 64 planes when the call reaches the 65th, declines. The kernel receives
flush-to-zero from guest FPCR and declines products that round up to the minimum normal while the Arm would flush them.
The hook counts `VIS_BOX_BOUNDARY` separately and preserves guest FPSR. Underflow below the rounding boundary can be
answered by the kernel because the lift and the Arm both flush the product.

In check mode the kernel result stays in a local variable while the lifted routine runs on the current context, at
the routine's address in build e0f3ccfa. A harness for another build must check that the site resolved there first.
The same entry callback lets the nested lifted call through. Check mode compares the Boolean, FPSR, the callee-saved
registers and the full vectors that callers keep in v16 through v19. It then returns the lifted result. It counts
each mismatch and reports the first one's detail. There are no guest-memory outputs to copy and compare.
